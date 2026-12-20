/*
Impstudio × MULTISTREAM — motor de transmissão para o OBS
Desenvolvido pelo Impstudio através de codificação de IA.

O que ele faz dentro do OBS:
  · horizontal: manda para outras plataformas o MESMO vídeo que o OBS já codifica para a live principal
    (não pesa de novo na placa de vídeo); sem live principal, cria um codificador só para isso;
  · vertical: monta um quadro 1080x1920 com a câmera, o jogo e a tela /vertical do servidor, e codifica uma vez só
    para todas as plataformas verticais;
  · avisa o servidor local (que fala com a doca) de 1 em 1 segundo como cada saída está.
Quem decide o que ligar é o servidor (servidor/multistream.js). A conversa é por um soquete local, uma linha JSON por recado.
As chaves de transmissão passam por aqui só na hora de ligar e nunca são escritas no registro do OBS.

Só usa a API em C do OBS (sem Qt): tudo que mexe no OBS roda na thread da interface (OBS_TASK_UI).
Licença: GNU GPL v2 ou posterior (ver LICENSE).
*/
#include "multistream.h"

#ifndef _WIN32
void multistream_iniciar(int) {}
void multistream_definir_doca(void *(*)(void)) {}
void multistream_definir_doca_vertical(DocaVertical) {}
void multistream_doca_mudou(void) {}
void multistream_parar(void) {}
#else

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <obs-module.h>
#include <obs-frontend-api.h>
#include <graphics/graphics.h>
#include <graphics/matrix4.h>
#include <media-io/video-io.h>
#include <util/config-file.h>
#include <util/platform.h>
/* util/threading.h usa intrínsecas só do MSVC; daqui só interessa esta função */
extern "C" __declspec(dllimport) void os_set_thread_name(const char *name);

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#define registrar(nivel, formato, ...) blog(nivel, "[Impstudio MULTISTREAM] " formato, ##__VA_ARGS__)

namespace {

constexpr uint32_t LARG = 1080, ALT = 1920;

/* ------------------------------------------------------------------ estado (só a thread da interface mexe) */
struct Saida {
	std::string id;
	bool vertical = false;
	obs_output_t *saida = nullptr;
	obs_service_t *servico = nullptr;
	obs_encoder_t *video = nullptr; /* referência própria: pode ser o codificador da live principal */
	obs_encoder_t *audio = nullptr;
	std::atomic<bool> caiu{false}; /* sinal "stop" do OBS chegou */
	std::atomic<int> codigo{0};
	bool parando = false;
	uint64_t parar_ate = 0;
	uint64_t no_ar_desde = 0;
	uint64_t bytes = 0, bytes_em = 0;
	int kbps = 0;
};
struct Encerrada { /* como a última tentativa terminou: a doca mostra o motivo */
	std::string id, erro;
};

struct Caixa { /* lugar de uma fonte no quadro 1080x1920 */
	int x, y, l, a;
};

struct Config {
	Caixa cam_jogando = {0, 140, 1080, 520}, cam_conversando = {0, 140, 1080, 700};
	Caixa jogo_jogando = {0, 772, 1080, 608}, jogo_sojogo = {0, 300, 1080, 608};
	bool jogo_preenche = false; /* corta as sobras do jogo para encher a caixa */
	std::string camera, jogo, modo = "auto", codificador, predefinicao;
	int zoom = 100, foco_x = 50, foco_y = 50;
	bool do_obs = true; /* qualidade: a mesma de OBS → Configurações → Saída → Transmissão */
	bool transicao = true; /* a vertical usa a mesma transição do OBS */
	int kbps_v = 6000, kbps_h = 6000, fps_v = 60, altura_v = 1920;
};

std::vector<std::unique_ptr<Saida>> saidas;
std::vector<Encerrada> encerradas;
Config cfg;

obs_encoder_t *video_h = nullptr; /* codificador próprio do horizontal (só sem live principal) */
obs_encoder_t *video_v = nullptr;

struct Quadro { /* a composição vertical */
	obs_scene_t *cena = nullptr;
	obs_source_t *pagina = nullptr;
	obs_sceneitem_t *i_cam = nullptr, *i_jogo = nullptr;
	obs_weak_source_t *cam = nullptr, *jogo = nullptr;
	std::string nome_cam, nome_jogo, modo;
	uint32_t cam_l = 0, cam_a = 0, jogo_l = 0, jogo_a = 0;
	bool refazer = true; /* a configuração mudou: posiciona de novo */
	obs_source_t *foto = nullptr, *midia = nullptr; /* transição: foto da tela antiga e o vídeo (stinger) */
	obs_sceneitem_t *i_foto = nullptr, *i_video = nullptr;
	std::string video_caminho;
	obs_view_t *visao = nullptr;
	video_t *video = nullptr;
} quadro;

/* A live vertical desenhada dentro de uma janela do OBS. São duas: no painel (VER A LIVE) e na doca Impstudio × VERTICAL. */
struct Encaixe {
	HWND h = nullptr;
	obs_display_t *tela = nullptr;
	bool visivel = false;
	void abrir(HWND pai, int x, int y, int l, int a);
	void fechar(void);
	void mostrar(bool sim);
	void cuidar(void);
};
Encaixe no_painel, na_doca;
void *(*pegar_doca)(void) = nullptr;
DocaVertical doca_v = {};

/* a transição do OBS que está acontecendo agora (só a thread da interface mexe; "pendente" é o aviso imediato) */
struct Transicao {
	bool ativa = false, trocou = false, video = false;
	std::string modo;
	uint64_t inicio = 0, troca = 0, fim = 0, soltar_ate = 0;
} trans;
std::atomic<bool> trans_pendente{false};
std::vector<obs_weak_source_t *> vigiadas; /* transições do OBS em que já pedimos para ser avisados */

bool trocando_colecao = false, principal_iniciando = false;
uint64_t princ_bytes = 0, princ_em = 0, princ_desde = 0;
int princ_kbps = 0;

/* ------------------------------------------------------------------ threads e soquete */
std::atomic<bool> saindo{false}, tique_na_fila{false}, pedir_status{false};
std::mutex trava_soquete;
SOCKET soquete = INVALID_SOCKET;
std::thread th_rede, th_relogio;
int porta_srv = 8815;

std::string txt(obs_data_t *d, const char *k)
{
	const char *s = obs_data_get_string(d, k);
	return s ? s : "";
}

void mandar(obs_data_t *d)
{
	const char *j = obs_data_get_json(d);
	if (!j)
		return;
	std::string linha(j);
	for (auto &c : linha)
		if (c == '\n' || c == '\r')
			c = ' ';
	linha += '\n';
	std::lock_guard<std::mutex> l(trava_soquete);
	size_t p = 0;
	while (soquete != INVALID_SOCKET && p < linha.size()) {
		int n = send(soquete, linha.data() + p, (int)(linha.size() - p), 0);
		if (n <= 0)
			break;
		p += (size_t)n;
	}
}

void mandar_evento(const char *ev)
{
	obs_data_t *d = obs_data_create();
	obs_data_set_string(d, "t", "evento");
	obs_data_set_string(d, "ev", ev);
	mandar(d);
	obs_data_release(d);
}

/* ------------------------------------------------------------------ quadro vertical */
obs_source_t *pegar(obs_weak_source_t *w)
{
	return w ? obs_weak_source_get_source(w) : nullptr;
}

void soltar_item(obs_sceneitem_t *&item, obs_weak_source_t *&fraca)
{
	if (item) {
		obs_sceneitem_remove(item);
		item = nullptr;
	}
	obs_weak_source_release(fraca);
	fraca = nullptr;
}

/* procura a fonte escolhida e a coloca no quadro; se ela foi trocada ou apagada, tira */
void cuidar_fonte(const std::string &quero, std::string &tenho, obs_sceneitem_t *&item, obs_weak_source_t *&fraca)
{
	obs_source_t *atual = pegar(fraca);
	const bool sumiu = fraca && (!atual || obs_source_removed(atual));
	obs_source_release(atual);
	if (sumiu || quero != tenho) {
		soltar_item(item, fraca);
		tenho = quero;
	}
	if (item || quero.empty() || trocando_colecao)
		return;
	obs_source_t *s = obs_get_source_by_name(quero.c_str());
	if (!s)
		return;
	item = obs_scene_add(quadro.cena, s);
	if (item) {
		fraca = obs_source_get_weak_source(s);
		obs_sceneitem_set_visible(item, false);
		obs_sceneitem_set_order(item, OBS_ORDER_MOVE_BOTTOM); /* a tela /vertical fica sempre por cima */
		obs_sceneitem_set_locked(item, true);
	}
	obs_source_release(s);
}

void encaixar(obs_sceneitem_t *item, float x, float y, float w, float h, enum obs_bounds_type tipo)
{
	vec2 pos, lim;
	vec2_set(&pos, x, y);
	vec2_set(&lim, w, h);
	obs_sceneitem_set_alignment(item, OBS_ALIGN_LEFT | OBS_ALIGN_TOP);
	obs_sceneitem_set_pos(item, &pos);
	obs_sceneitem_set_bounds_type(item, tipo);
	obs_sceneitem_set_bounds_alignment(item, OBS_ALIGN_CENTER);
	obs_sceneitem_set_bounds(item, &lim);
}

/* preenche a caixa inteira, sem esticar: corta o que sobra, com zoom e foco (a câmera usa os da doca) */
void preencher(obs_sceneitem_t *item, const Caixa &k, uint32_t sl, uint32_t sa, int zoom, int fx, int fy)
{
	const double base = std::max((double)k.l / sl, (double)k.a / sa) * std::max(100, zoom) / 100.0;
	const double vl = std::min((double)sl, k.l / base), va = std::min((double)sa, k.a / base);
	obs_sceneitem_crop c = {};
	c.left = (int)((sl - vl) * fx / 100.0);
	c.right = (int)(sl - vl) - c.left;
	c.top = (int)((sa - va) * fy / 100.0);
	c.bottom = (int)(sa - va) - c.top;
	obs_sceneitem_set_crop(item, &c);
	encaixar(item, (float)k.x, (float)k.y, (float)k.l, (float)k.a, OBS_BOUNDS_STRETCH);
}

/* Só mostra na vertical o que está no ar na cena principal: se a câmera sai da cena (Volto Já), sai daqui também. */
void mandar_status(void);
void limpar_transicao(void);

std::string modo_certo(bool cam, bool jogo)
{
	if (cfg.modo == "espera" || (!cam && !jogo))
		return "espera";
	if (cfg.modo == "conversando" && cam)
		return "conversando";
	if (cam && jogo)
		return "jogando";
	return cam ? "conversando" : "sojogo";
}

bool no_ar(obs_weak_source_t *w)
{
	obs_source_t *s = pegar(w);
	const bool ok = s && obs_source_active(s);
	obs_source_release(s);
	return ok;
}

/* modo_fixo: durante uma transição, quem diz a tela certa é a cena de destino */
void arrumar_quadro(const std::string *modo_fixo = nullptr)
{
	if (!quadro.cena || (!modo_fixo && (trans.ativa || trans_pendente)))
		return;
	cuidar_fonte(cfg.camera, quadro.nome_cam, quadro.i_cam, quadro.cam);
	cuidar_fonte(cfg.jogo, quadro.nome_jogo, quadro.i_jogo, quadro.jogo);
	const std::string modo = modo_fixo ? *modo_fixo : modo_certo(no_ar(quadro.cam), no_ar(quadro.jogo));

	auto medir_fonte = [](obs_weak_source_t *w, uint32_t &l, uint32_t &a) {
		obs_source_t *s = pegar(w);
		l = s ? obs_source_get_width(s) : 0;
		a = s ? obs_source_get_height(s) : 0;
		obs_source_release(s);
	};
	uint32_t sl, sa, jl, ja;
	medir_fonte(quadro.cam, sl, sa);
	medir_fonte(quadro.jogo, jl, ja);

	const bool com_cam = (modo == "jogando" || modo == "conversando") && quadro.i_cam && sl && sa;
	const bool com_jogo = (modo == "jogando" || modo == "sojogo") && quadro.i_jogo;
	const bool mudou = modo != quadro.modo;

	const bool refazer = mudou || quadro.refazer;

	if (com_cam && (refazer || sl != quadro.cam_l || sa != quadro.cam_a || !obs_sceneitem_visible(quadro.i_cam))) {
		preencher(quadro.i_cam, modo == "jogando" ? cfg.cam_jogando : cfg.cam_conversando, sl, sa, cfg.zoom, cfg.foco_x, cfg.foco_y);
		quadro.cam_l = sl;
		quadro.cam_a = sa;
	}
	if (com_jogo && (refazer || jl != quadro.jogo_l || ja != quadro.jogo_a || !obs_sceneitem_visible(quadro.i_jogo))) {
		const Caixa &k = modo == "jogando" ? cfg.jogo_jogando : cfg.jogo_sojogo;
		if (cfg.jogo_preenche && jl && ja) {
			preencher(quadro.i_jogo, k, jl, ja, 100, 50, 50);
		} else {
			obs_sceneitem_crop inteiro = {};
			obs_sceneitem_set_crop(quadro.i_jogo, &inteiro);
			encaixar(quadro.i_jogo, (float)k.x, (float)k.y, (float)k.l, (float)k.a, OBS_BOUNDS_SCALE_INNER);
		}
		quadro.jogo_l = jl;
		quadro.jogo_a = ja;
	}
	quadro.refazer = false;
	if (quadro.i_cam && obs_sceneitem_visible(quadro.i_cam) != com_cam)
		obs_sceneitem_set_visible(quadro.i_cam, com_cam);
	if (quadro.i_jogo && obs_sceneitem_visible(quadro.i_jogo) != com_jogo)
		obs_sceneitem_set_visible(quadro.i_jogo, com_jogo);
	if (mudou) {
		quadro.modo = modo;
		mandar_status(); /* a tela /vertical muda junto, sem esperar o próximo segundo */
	}
}

void montar_quadro(void)
{
	if (quadro.cena)
		return;
	quadro.cena = obs_scene_create_private("impstudio-vertical");
	obs_data_t *b = obs_data_create();
	const std::string url = "http://127.0.0.1:" + std::to_string(porta_srv) + "/vertical";
	obs_data_set_string(b, "url", url.c_str());
	obs_data_set_int(b, "width", LARG);
	obs_data_set_int(b, "height", ALT);
	obs_data_set_bool(b, "fps_custom", true);
	obs_data_set_int(b, "fps", 30);
	obs_data_set_string(b, "css", "body { background-color: rgba(0,0,0,0); margin: 0; overflow: hidden; }");
	quadro.pagina = obs_source_create_private("browser_source", "impstudio-vertical-tela", b);
	obs_data_release(b);
	if (quadro.pagina)
		obs_scene_add(quadro.cena, quadro.pagina);
	arrumar_quadro();
}

int altura_vertical(void);
bool ligar_video_vertical(void)
{
	if (quadro.video)
		return true;
	montar_quadro();
	obs_video_info ovi = {};
	if (!obs_get_video_info(&ovi))
		return false;
	ovi.base_width = LARG;
	ovi.base_height = ALT;
	ovi.output_height = altura_vertical() == 1280 ? 1280 : ALT;
	ovi.output_width = ovi.output_height * 9 / 16;
	ovi.gpu_conversion = true;
	quadro.visao = obs_view_create();
	obs_view_set_source(quadro.visao, 0, obs_scene_get_source(quadro.cena));
	quadro.video = obs_view_add2(quadro.visao, &ovi);
	if (!quadro.video) {
		obs_view_set_source(quadro.visao, 0, nullptr);
		obs_view_destroy(quadro.visao);
		quadro.visao = nullptr;
		return false;
	}
	registrar(LOG_INFO, "quadro vertical ligado: %ux%u", ovi.output_width, ovi.output_height);
	return true;
}

/* só depois que nenhum codificador usa mais o vídeo vertical */
void desligar_video_vertical(void)
{
	if (!quadro.visao)
		return;
	obs_view_set_source(quadro.visao, 0, nullptr);
	obs_view_remove(quadro.visao);
	obs_view_destroy(quadro.visao);
	quadro.visao = nullptr;
	quadro.video = nullptr;
	registrar(LOG_INFO, "quadro vertical desligado");
}

void desmontar_quadro(void)
{
	if (!quadro.cena || quadro.visao || no_painel.h || na_doca.h)
		return;
	limpar_transicao();
	obs_source_release(quadro.foto);
	obs_source_release(quadro.midia);
	soltar_item(quadro.i_cam, quadro.cam);
	soltar_item(quadro.i_jogo, quadro.jogo);
	obs_source_release(quadro.pagina);
	obs_scene_release(quadro.cena);
	quadro = Quadro();
}

/* ------------------------------------------------------------------ transição: a mesma do OBS, na vertical
   Vídeo (stinger): toca o mesmo arquivo em tela cheia, sem esticar (o centro do vídeo), e troca a tela no mesmo ponto.
   As outras (esmaecer, deslizar, empurrar...): uma foto da tela antiga some por cima da nova. Corte seco continua seco. */
struct Foto { /* fonte interna que desenha a foto */
	gs_texrender_t *tr = nullptr;
	std::atomic<bool> tem{false};
	std::atomic<uint64_t> inicio{0};
	std::atomic<int> dur{0}, dx{0}, dy{0}; /* dx/dy diferente de 0 = sai deslizando */
};
gs_effect_t *efeito_foto = nullptr;
Foto *foto_atual = nullptr;

const char *EFEITO_FOTO = R"(
uniform float4x4 ViewProj; uniform texture2d image; uniform float alfa;
sampler_state amostra { Filter = Linear; AddressU = Clamp; AddressV = Clamp; };
struct V { float4 pos : POSITION; float2 uv : TEXCOORD0; };
V vs(V v) { V o; o.pos = mul(float4(v.pos.xyz, 1.0), ViewProj); o.uv = v.uv; return o; }
float4 ps(V v) : TARGET { return float4(image.Sample(amostra, v.uv).rgb * alfa, alfa); }
technique Draw { pass { vertex_shader = vs(v); pixel_shader = ps(v); } }
)";

const char *foto_nome(void *)
{
	return "Impstudio: foto da transição";
}
void *foto_criar(obs_data_t *, obs_source_t *)
{
	auto *f = new Foto();
	obs_enter_graphics();
	f->tr = gs_texrender_create(GS_BGRA, GS_ZS_NONE);
	if (!efeito_foto) {
		char *erro = nullptr;
		efeito_foto = gs_effect_create(EFEITO_FOTO, "impstudio-foto", &erro);
		if (erro)
			registrar(LOG_WARNING, "efeito da transição: %s", erro);
		bfree(erro);
	}
	obs_leave_graphics();
	foto_atual = f;
	return f;
}
void foto_destruir(void *d)
{
	auto *f = static_cast<Foto *>(d);
	if (foto_atual == f)
		foto_atual = nullptr;
	obs_enter_graphics();
	gs_texrender_destroy(f->tr);
	obs_leave_graphics();
	delete f;
}
void foto_desenhar(void *d, gs_effect_t *)
{
	auto *f = static_cast<Foto *>(d);
	gs_texture_t *t = f->tem && efeito_foto ? gs_texrender_get_texture(f->tr) : nullptr;
	if (!t)
		return;
	const uint64_t ini = f->inicio, agora = obs_get_video_frame_time();
	const float p = agora <= ini || !f->dur ? 0.f : std::min(1.f, (float)(agora - ini) / 1e6f / (float)f->dur);
	if (p >= 1.f)
		return;
	const float s = p * p * (3.f - 2.f * p); /* começa e termina suave */
	const bool desliza = f->dx || f->dy;
	const bool srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	gs_effect_set_texture(gs_effect_get_param_by_name(efeito_foto, "image"), t);
	gs_effect_set_float(gs_effect_get_param_by_name(efeito_foto, "alfa"), desliza ? 1.f : 1.f - s);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	gs_matrix_push();
	if (desliza)
		gs_matrix_translate3f(s * f->dx * (float)LARG, s * f->dy * (float)ALT, 0.f);
	while (gs_effect_loop(efeito_foto, "Draw"))
		gs_draw_sprite(t, 0, LARG, ALT);
	gs_matrix_pop();
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(srgb);
}
uint32_t foto_l(void *)
{
	return LARG;
}
uint32_t foto_a(void *)
{
	return ALT;
}
void registrar_foto(void)
{
	obs_source_info i = {};
	i.id = "impstudio_multistream_foto";
	i.type = OBS_SOURCE_TYPE_INPUT;
	i.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_CAP_DISABLED; /* não aparece na lista de fontes */
	i.get_name = foto_nome;
	i.create = foto_criar;
	i.destroy = foto_destruir;
	i.video_render = foto_desenhar;
	i.get_width = foto_l;
	i.get_height = foto_a;
	obs_register_source(&i);
}

bool fotografar(int dur, int dx, int dy)
{
	if (!quadro.foto) {
		quadro.foto = obs_source_create_private("impstudio_multistream_foto", "impstudio-vertical-foto", nullptr);
		quadro.i_foto = quadro.foto ? obs_scene_add(quadro.cena, quadro.foto) : nullptr;
	}
	Foto *f = foto_atual;
	if (!quadro.i_foto || !f)
		return false;
	obs_sceneitem_set_visible(quadro.i_foto, false);
	f->tem = false;
	obs_enter_graphics();
	gs_texrender_reset(f->tr);
	if (gs_texrender_begin(f->tr, LARG, ALT)) {
		vec4 preto;
		vec4_zero(&preto);
		gs_clear(GS_CLEAR_COLOR, &preto, 0.f, 0);
		gs_ortho(0.f, (float)LARG, 0.f, (float)ALT, -100.f, 100.f);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA);
		obs_source_video_render(obs_scene_get_source(quadro.cena));
		gs_blend_state_pop();
		gs_texrender_end(f->tr);
		f->tem = true;
	}
	obs_leave_graphics();
	f->dur = dur;
	f->dx = dx;
	f->dy = dy;
	f->inicio = os_gettime_ns() + 100000000ULL; /* espera a tela nova se arrumar por baixo antes de começar a sair */
	obs_sceneitem_set_order(quadro.i_foto, OBS_ORDER_MOVE_TOP);
	obs_sceneitem_set_visible(quadro.i_foto, f->tem);
	return f->tem;
}

/* deixa o vídeo da transição carregado antes da primeira troca, para entrar junto com a horizontal */
bool preparar_video(obs_data_t *st)
{
	const std::string cam = txt(st, "path");
	if (cam.empty() || obs_data_get_bool(st, "track_matte_enabled")) /* vídeo com máscara separada: usa a foto */
		return false;
	if (quadro.i_video && cam == quadro.video_caminho)
		return true;
	if (quadro.i_video) {
		obs_sceneitem_remove(quadro.i_video);
		quadro.i_video = nullptr;
		obs_source_release(quadro.midia);
		quadro.midia = nullptr;
	}
	obs_data_t *m = obs_data_create();
	obs_data_set_string(m, "local_file", cam.c_str());
	obs_data_set_bool(m, "is_local_file", true);
	obs_data_set_bool(m, "looping", false);
	obs_data_set_bool(m, "restart_on_activate", false);
	obs_data_set_bool(m, "close_when_inactive", false);
	obs_data_set_bool(m, "clear_on_media_end", true);
	obs_data_set_bool(m, "hw_decode", obs_data_get_bool(st, "hw_decode"));
	quadro.midia = obs_source_create_private("ffmpeg_source", "impstudio-vertical-transicao", m);
	obs_data_release(m);
	if (!quadro.midia)
		return false;
	obs_source_set_audio_mixers(quadro.midia, 0); /* o som da transição já sai pela horizontal */
	quadro.i_video = obs_scene_add(quadro.cena, quadro.midia);
	quadro.video_caminho = cam;
	if (!quadro.i_video)
		return false;
	obs_sceneitem_set_visible(quadro.i_video, false);
	encaixar(quadro.i_video, 0, 0, LARG, ALT, OBS_BOUNDS_SCALE_OUTER); /* preenche a altura; as laterais passam da tela */
	return true;
}

void limpar_transicao(void)
{
	if (quadro.i_video)
		obs_sceneitem_set_visible(quadro.i_video, false);
	if (quadro.i_foto)
		obs_sceneitem_set_visible(quadro.i_foto, false);
	if (foto_atual)
		foto_atual->tem = false;
	trans = Transicao();
	trans_pendente = false;
}

struct Busca {
	obs_source_t *quem;
	bool achou;
};
void procurar(obs_source_t *, obs_source_t *filho, void *p)
{
	auto *b = static_cast<Busca *>(p);
	if (filho == b->quem)
		b->achou = true;
}
bool cena_tem(obs_source_t *cena, obs_weak_source_t *w)
{
	obs_source_t *s = pegar(w);
	Busca b = {s, s && s == cena};
	if (s && cena)
		obs_source_enum_active_tree(cena, procurar, &b);
	obs_source_release(s);
	return b.achou;
}

/* roda na interface assim que o OBS começa a trocar de cena */
void comecar_transicao(void *param)
{
	auto *w = static_cast<obs_weak_source_t *>(param);
	obs_source_t *t = obs_weak_source_get_source(w);
	obs_weak_source_release(w);
	if (!t || saindo || !quadro.cena || !cfg.transicao || trocando_colecao) {
		trans_pendente = false;
		obs_source_release(t);
		return;
	}
	const std::string id = obs_source_get_unversioned_id(t);
	obs_source_t *destino = obs_transition_get_source(t, OBS_TRANSITION_SOURCE_B);
	const std::string modo = modo_certo(cena_tem(destino, quadro.cam), cena_tem(destino, quadro.jogo));
	obs_source_release(destino);
	obs_data_t *st = obs_source_get_settings(t);
	const uint64_t agora = os_gettime_ns();
	limpar_transicao();
	trans.modo = modo;
	trans.inicio = trans.troca = agora;
	if (id == "obs_stinger_transition" && preparar_video(st)) {
		double ponto = (double)obs_data_get_int(st, "transition_point");
		obs_video_info ovi;
		if (obs_data_get_int(st, "tp_type") == 1 && obs_get_video_info(&ovi)) /* ponto em quadros, não em milissegundos */
			ponto = ponto * 1000.0 * ovi.fps_den / ovi.fps_num;
		trans.video = true;
		trans.troca = agora + (uint64_t)(std::max(0.0, ponto) * 1e6);
		trans.fim = trans.troca + 15000000000ULL; /* termina quando o vídeo acabar; isto é só um limite */
		obs_sceneitem_set_order(quadro.i_video, OBS_ORDER_MOVE_TOP);
		obs_sceneitem_set_visible(quadro.i_video, true);
		obs_source_media_restart(quadro.midia);
	} else if (id != "cut_transition" && modo != quadro.modo) {
		const int dur = id == "obs_stinger_transition" ? 400 : std::max(100, std::min(5000, obs_frontend_get_transition_duration()));
		int dx = 0, dy = 0;
		if (id == "slide_transition" || id == "swipe_transition") {
			const std::string dir = txt(st, "direction");
			dx = dir == "right" ? 1 : dir == "up" || dir == "down" ? 0 : -1;
			dy = dir == "up" ? -1 : dir == "down" ? 1 : 0;
		}
		fotografar(dur, dx, dy);
		trans.fim = agora + ((uint64_t)dur + 150) * 1000000ULL;
	} else {
		trans.fim = agora + (uint64_t)std::max(50, obs_frontend_get_transition_duration()) * 1000000ULL;
	}
	trans.ativa = true;
	trans_pendente = false;
	if (trans.troca <= agora) {
		trans.trocou = true;
		arrumar_quadro(&trans.modo);
	}
	obs_data_release(st);
	obs_source_release(t);
}

void andar_transicao(void)
{
	if (!trans.ativa)
		return;
	const uint64_t agora = os_gettime_ns();
	if (trans.soltar_ate) {
		/* O desenho acabou, mas o OBS ainda pode manter a cena antiga ativa por uns instantes. Segura a tela de destino
		   até ela sair de vez: sem isso a câmera reaparecia por um momento ao entrar no Volto Já. */
		if (modo_certo(no_ar(quadro.cam), no_ar(quadro.jogo)) == trans.modo || agora > trans.soltar_ate) {
			trans = Transicao();
			arrumar_quadro();
		}
		return;
	}
	if (!trans.trocou && agora >= trans.troca) {
		trans.trocou = true;
		arrumar_quadro(&trans.modo);
	}
	bool acabou = agora >= trans.fim;
	if (trans.video && trans.trocou && !acabou) {
		const enum obs_media_state e = obs_source_media_get_state(quadro.midia);
		acabou = (e == OBS_MEDIA_STATE_ENDED || e == OBS_MEDIA_STATE_STOPPED || e == OBS_MEDIA_STATE_ERROR) && agora > trans.inicio + 200000000ULL;
	}
	if (acabou) {
		const std::string modo = trans.modo;
		const bool pendente = trans_pendente; /* outra troca de cena já pode ter começado */
		limpar_transicao();
		trans_pendente = pendente;
		trans.ativa = trans.trocou = true;
		trans.modo = modo;
		trans.soltar_ate = agora + 3000000000ULL;
	}
}

std::atomic<bool> passo_na_fila{false};
void passo(void *)
{
	passo_na_fila = false;
	if (!saindo)
		andar_transicao();
}
std::atomic<bool> trans_andando{false};
void cada_quadro(void *, float)
{
	if (trans_andando && !passo_na_fila.exchange(true))
		obs_queue_task(OBS_TASK_UI, passo, nullptr, false);
}

void ao_transicionar(void *, calldata_t *cd)
{
	obs_source_t *t = static_cast<obs_source_t *>(calldata_ptr(cd, "source"));
	if (!t || saindo || !trans_andando)
		return;
	trans_pendente = true; /* segura a tela atual até a interface tratar (logo em seguida) */
	obs_queue_task(OBS_TASK_UI, comecar_transicao, obs_source_get_weak_source(t), false);
}

void largar_transicoes(void)
{
	for (auto *w : vigiadas) {
		if (obs_source_t *t = obs_weak_source_get_source(w)) {
			signal_handler_disconnect(obs_source_get_signal_handler(t), "transition_start", ao_transicionar, nullptr);
			obs_source_release(t);
		}
		obs_weak_source_release(w);
	}
	vigiadas.clear();
}
/* pede aviso a todas as transições do OBS (a pessoa pode usar mais de uma) e já carrega o vídeo da atual */
void vigiar_transicoes(void)
{
	if (trocando_colecao)
		return;
	largar_transicoes();
	obs_frontend_source_list l = {};
	obs_frontend_get_transitions(&l);
	for (size_t i = 0; i < l.sources.num; i++) {
		signal_handler_connect(obs_source_get_signal_handler(l.sources.array[i]), "transition_start", ao_transicionar, nullptr);
		vigiadas.push_back(obs_source_get_weak_source(l.sources.array[i]));
	}
	obs_frontend_source_list_free(&l);
	obs_source_t *t = obs_frontend_get_current_transition();
	if (t && quadro.cena && cfg.transicao && strcmp(obs_source_get_unversioned_id(t), "obs_stinger_transition") == 0) {
		obs_data_t *st = obs_source_get_settings(t);
		if (!trans.ativa)
			preparar_video(st);
		obs_data_release(st);
	}
	obs_source_release(t);
}

/* ------------------------------------------------------------------ prévia (janela) */
void desenhar_previa(void *, uint32_t cx, uint32_t cy)
{
	obs_source_t *s = quadro.cena ? obs_scene_get_source(quadro.cena) : nullptr;
	if (!s)
		return;
	const float e = std::min((float)cx / LARG, (float)cy / ALT);
	const int w = (int)(LARG * e), h = (int)(ALT * e);
	gs_viewport_push();
	gs_projection_push();
	gs_ortho(0.0f, (float)LARG, 0.0f, (float)ALT, -100.0f, 100.0f);
	gs_set_viewport(((int)cx - w) / 2, ((int)cy - h) / 2, w, h);
	obs_source_video_render(s);
	gs_projection_pop();
	gs_viewport_pop();
}

/* escondida (outra aba na frente, OBS minimizado) = não gasta placa de vídeo */
void Encaixe::mostrar(bool sim)
{
	if (sim == visivel || !quadro.cena)
		return;
	visivel = sim;
	obs_display_set_enabled(tela, sim);
	obs_source_t *s = obs_scene_get_source(quadro.cena);
	if (sim)
		obs_source_inc_showing(s);
	else
		obs_source_dec_showing(s);
}

void Encaixe::fechar(void)
{
	if (!h)
		return;
	mostrar(false);
	obs_display_remove_draw_callback(tela, desenhar_previa, nullptr);
	obs_display_destroy(tela);
	tela = nullptr;
	HWND pai = IsWindow(h) ? GetParent(h) : nullptr;
	if (IsWindow(h)) /* se a doca foi destruída, o Windows já levou a janela junto */
		DestroyWindow(h);
	h = nullptr;
	if (pai && !saindo) /* o que estava por baixo volta a aparecer inteiro */
		RedrawWindow(pai, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
	desmontar_quadro();
	pedir_status = true;
}

LRESULT CALLBACK proc_previa(HWND h, UINT m, WPARAM w, LPARAM l) /* só aparece: os cliques passam para a doca */
{
	return m == WM_ERASEBKGND ? 1 : m == WM_NCHITTEST ? HTTRANSPARENT : DefWindowProcW(h, m, w, l);
}

bool classe_previa(HINSTANCE *inst)
{
	static bool classe = false;
	GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			   reinterpret_cast<LPCWSTR>(&proc_previa), inst);
	if (!classe) {
		WNDCLASSW wc = {};
		wc.lpfnWndProc = proc_previa;
		wc.hInstance = *inst;
		wc.lpszClassName = L"ImpstudioVerticalPrevia";
		classe = RegisterClassW(&wc) != 0;
	}
	return classe;
}

/* x, y, l, a: o retângulo dentro de "pai", em pixels */
void Encaixe::abrir(HWND pai, int x, int y, int l, int a)
{
	if (!pai || !IsWindow(pai) || l < 20 || a < 20)
		return fechar();
	if (h && (!IsWindow(h) || GetParent(h) != pai))
		fechar(); /* a doca foi solta ou recriada */
	if (!h) {
		HINSTANCE inst = nullptr;
		if (!classe_previa(&inst))
			return;
		h = CreateWindowExW(WS_EX_NOACTIVATE, L"ImpstudioVerticalPrevia", L"", WS_CHILD | WS_CLIPSIBLINGS, x, y, l, a, pai, nullptr, inst, nullptr);
		if (!h)
			return;
		montar_quadro();
		gs_init_data g = {};
		g.cx = (uint32_t)l;
		g.cy = (uint32_t)a;
		g.format = GS_BGRA;
		g.zsformat = GS_ZS_NONE;
		g.window.hwnd = h;
		tela = obs_display_create(&g, 0xFF121112);
		obs_display_set_enabled(tela, false);
		obs_display_add_draw_callback(tela, desenhar_previa, nullptr);
		pedir_status = true;
	}
	SetWindowPos(h, HWND_TOP, x, y, l, a, SWP_NOACTIVATE | SWP_SHOWWINDOW);
	obs_display_resize(tela, (uint32_t)l, (uint32_t)a);
	cuidar();
}

void Encaixe::cuidar(void)
{
	if (!h)
		return;
	if (!IsWindow(h))
		return fechar();
	mostrar(IsWindowVisible(h) && !IsIconic(GetAncestor(h, GA_ROOT)));
}

/* a doca VERTICAL ocupa a janela dela inteira; aberta mas escondida atrás de outra aba, fica pronta sem desenhar */
void cuidar_doca_vertical(void)
{
	if (!doca_v.janela || saindo)
		return;
	if (!doca_v.aberta())
		return na_doca.fechar();
	HWND pai = static_cast<HWND>(doca_v.janela());
	RECT r = {}, f = {};
	if (!pai || !GetClientRect(pai, &r))
		return na_doca.fechar();
	if (na_doca.h && IsWindow(na_doca.h) && GetParent(na_doca.h) == pai && GetClientRect(na_doca.h, &f) && f.right == r.right && f.bottom == r.bottom)
		return na_doca.cuidar();
	if (IsWindowVisible(pai))
		na_doca.abrir(pai, 0, 0, r.right, r.bottom);
}

/* ------------------------------------------------------------------ codificadores */
bool tem_codificador(const char *id)
{
	const char *k = nullptr;
	for (size_t i = 0; obs_enum_encoder_types(i, &k); i++)
		if (strcmp(k, id) == 0)
			return true;
	return false;
}

const char *CODIFICADORES[] = {"obs_nvenc_h264_tex", "jim_nvenc", "h264_texture_amf", "obs_qsv11_v2", "obs_x264"};

obs_data_t *qualidade_do_obs(std::string &id);

std::vector<std::string> ordem_codificadores(void)
{
	std::vector<std::string> o;
	if (cfg.do_obs) {
		std::string id;
		obs_data_release(qualidade_do_obs(id));
		if (tem_codificador(id.c_str()))
			o.push_back(id);
	} else if (!cfg.codificador.empty() && tem_codificador(cfg.codificador.c_str()))
		o.push_back(cfg.codificador);
	for (const char *id : CODIFICADORES)
		if (tem_codificador(id) && (o.empty() || o[0] != id))
			o.push_back(id);
	return o;
}

/* O que está em OBS → Configurações → Saída → Transmissão (modo simples ou avançado), com o limite que o OBS aplica para a
   plataforma principal. Devolve as opções do codificador (quem chama solta) e escreve o codificador em "id". */
obs_data_t *qualidade_do_obs(std::string &id)
{
	config_t *c = obs_frontend_get_profile_config();
	if (!c)
		return nullptr;
	auto ini = [c](const char *secao, const char *k) {
		const char *v = config_get_string(c, secao, k);
		return std::string(v ? v : "");
	};
	obs_data_t *s = nullptr;
	if (ini("Output", "Mode") == "Advanced") {
		id = ini("AdvOut", "Encoder");
		char *perfil = obs_frontend_get_current_profile_path();
		if (perfil)
			s = obs_data_create_from_json_file((std::string(perfil) + "/streamEncoder.json").c_str());
		bfree(perfil);
		if (!s)
			s = obs_data_create();
	} else {
		const std::string e = ini("SimpleOutput", "StreamEncoder");
		const bool nv = e.find("nvenc") != std::string::npos, amd = e.find("amd") != std::string::npos, qsv = e.find("qsv") != std::string::npos;
		id = nv ? (tem_codificador("obs_nvenc_h264_tex") ? "obs_nvenc_h264_tex" : "jim_nvenc") : amd ? "h264_texture_amf" : qsv ? "obs_qsv11_v2" : "obs_x264";
		s = obs_data_create();
		obs_data_set_string(s, "rate_control", "CBR");
		obs_data_set_int(s, "bitrate", (long long)config_get_uint(c, "SimpleOutput", "VBitrate"));
		const std::string p = ini("SimpleOutput", nv ? "NVENCPreset2" : amd ? "AMDPreset" : qsv ? "QSVPreset" : "Preset");
		if (!p.empty())
			obs_data_set_string(s, qsv ? "target_usage" : "preset", p.c_str());
	}
	/* HEVC e AV1 não servem para todas as plataformas: fica a mesma taxa, em H.264 */
	const char *cod = id.empty() ? nullptr : obs_get_encoder_codec(id.c_str());
	if (!cod || strcmp(cod, "h264") != 0) {
		const long long kb = obs_data_get_int(s, "bitrate");
		obs_data_release(s);
		s = obs_data_create();
		if (kb > 0)
			obs_data_set_int(s, "bitrate", kb);
		id.clear();
	}
	obs_service_t *sv = obs_frontend_get_streaming_service();
	if (sv && !config_get_bool(c, "Stream1", "IgnoreRecommended"))
		obs_service_apply_encoder_settings(sv, s, nullptr);
	if (obs_data_get_int(s, "keyint_sec") <= 0)
		obs_data_set_int(s, "keyint_sec", 2);
	return s;
}

/* altura do vídeo em pé equivalente à saída do OBS: 1080p deitado = 1080x1920 em pé; 720p = 720x1280 */
int altura_vertical(void)
{
	obs_video_info ovi;
	if (cfg.do_obs && obs_get_video_info(&ovi))
		return ovi.output_height < 1000 ? 1280 : 1920;
	return cfg.altura_v;
}

obs_encoder_t *criar_codificador(const std::string &id, const char *nome, int kbps, video_t *video, int fps)
{
	if (cfg.do_obs) { /* igual ao OBS; se o codificador dele não abrir, o próximo da lista entra com a mesma taxa */
		std::string do_obs;
		obs_data_t *o = qualidade_do_obs(do_obs);
		const int kb = o ? (int)obs_data_get_int(o, "bitrate") : 0;
		obs_encoder_t *e = o && do_obs == id ? obs_video_encoder_create(id.c_str(), nome, o, nullptr) : nullptr;
		obs_data_release(o);
		if (e) {
			obs_encoder_set_video(e, video);
			return e;
		}
		kbps = kb > 0 ? kb : kbps;
		fps = 60;
	}
	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "rate_control", "CBR");
	obs_data_set_int(s, "bitrate", kbps);
	obs_data_set_int(s, "keyint_sec", 2);
	obs_data_set_string(s, "profile", "high");
	obs_data_set_int(s, "bf", 2);
	if (id == "obs_x264") {
		obs_data_set_string(s, "preset", "veryfast");
	} else if (id.find("nvenc") != std::string::npos) {
		const char *p = cfg.predefinicao == "leve" ? "p3" : cfg.predefinicao == "capricho" ? "p6" : "p5";
		obs_data_set_string(s, "preset", p);
		obs_data_set_string(s, "preset2", p);
	}
	obs_encoder_t *e = obs_video_encoder_create(id.c_str(), nome, s, nullptr);
	obs_data_release(s);
	if (!e)
		return nullptr;
	obs_encoder_set_video(e, video);
	obs_video_info ovi;
	if (fps == 30 && obs_get_video_info(&ovi) && ovi.fps_den && ovi.fps_num / ovi.fps_den >= 50)
		obs_encoder_set_frame_rate_divisor(e, 2);
	return e;
}

/* devolve uma referência nova */
obs_encoder_t *video_da_principal(void)
{
	if (!obs_frontend_streaming_active())
		return nullptr;
	obs_output_t *o = obs_frontend_get_streaming_output();
	obs_encoder_t *e = o && obs_output_active(o) ? obs_output_get_video_encoder(o) : nullptr;
	const char *cod = e ? obs_encoder_get_codec(e) : nullptr;
	obs_encoder_t *r = cod && strcmp(cod, "h264") == 0 ? obs_encoder_get_ref(e) : nullptr;
	obs_output_release(o);
	return r;
}

/* ------------------------------------------------------------------ saídas */
void ao_parar(void *p, calldata_t *cd)
{
	auto *s = static_cast<Saida *>(p);
	s->codigo = (int)calldata_int(cd, "code");
	s->caiu = true;
	pedir_status = true;
}

std::string motivo(int codigo, const char *detalhe)
{
	switch (codigo) {
	case OBS_OUTPUT_SUCCESS:
		return "";
	case OBS_OUTPUT_BAD_PATH:
		return "endereço do servidor inválido";
	case OBS_OUTPUT_CONNECT_FAILED:
		return "não consegui conectar no servidor da plataforma";
	case OBS_OUTPUT_INVALID_STREAM:
		return "a plataforma recusou a chave (confira se ela é a de hoje)";
	case OBS_OUTPUT_DISCONNECTED:
		return "a plataforma derrubou a conexão";
	case OBS_OUTPUT_ENCODE_ERROR:
		return "o codificador de vídeo falhou (tente outro em Qualidade)";
	}
	return detalhe && *detalhe ? detalhe : "a transmissão parou com erro";
}

struct Procura {
	const std::string *chave;
	bool achou;
};
bool ver_chave(void *p, obs_output_t *o)
{
	auto *q = static_cast<Procura *>(p);
	if (!obs_output_active(o))
		return true;
	obs_service_t *s = obs_output_get_service(o);
	const char *k = s ? obs_service_get_connect_info(s, OBS_SERVICE_CONNECT_INFO_STREAM_KEY) : nullptr;
	if (k && *q->chave == k)
		q->achou = true;
	return !q->achou;
}

void guardar_fim(const std::string &id, const std::string &erro)
{
	for (auto it = encerradas.begin(); it != encerradas.end(); ++it)
		if (it->id == id) {
			encerradas.erase(it);
			break;
		}
	if (!erro.empty())
		encerradas.push_back({id, erro});
	pedir_status = true;
}

void soltar_saida(Saida *s)
{
	if (s->saida)
		signal_handler_disconnect(obs_output_get_signal_handler(s->saida), "stop", ao_parar, s);
	obs_output_release(s->saida);
	obs_service_release(s->servico);
	obs_encoder_release(s->video);
	obs_encoder_release(s->audio);
}

Saida *achar(const std::string &id)
{
	for (auto &s : saidas)
		if (s->id == id)
			return s.get();
	return nullptr;
}

/* solta codificadores e o quadro quando ninguém mais usa */
void faxina(void)
{
	bool v = false, h = false;
	for (auto &s : saidas)
		(s->vertical ? v : h) = true;
	if (!h && video_h) {
		obs_encoder_release(video_h);
		video_h = nullptr;
	}
	if (!v) {
		if (video_v) {
			obs_encoder_release(video_v);
			video_v = nullptr;
		}
		desligar_video_vertical();
		desmontar_quadro();
	}
}

void iniciar_saida(obs_data_t *d)
{
	const std::string id = txt(d, "id"), servidor = txt(d, "servidor"), chave = txt(d, "chave");
	if (id.empty() || achar(id))
		return;
	guardar_fim(id, "");
	if (servidor.empty() || chave.empty())
		return guardar_fim(id, "falta o servidor ou a chave");
	Procura q = {&chave, false};
	obs_enum_outputs(ver_chave, &q);
	if (q.achou)
		return guardar_fim(id, "essa chave já está no ar por outro plugin ou pelo próprio OBS");

	auto s = std::make_unique<Saida>();
	s->id = id;
	s->vertical = txt(d, "formato") == "v";
	if (s->vertical && !ligar_video_vertical()) {
		faxina();
		return guardar_fim(id, "não consegui montar o quadro vertical");
	}

	obs_data_t *sd = obs_data_create();
	obs_data_set_string(sd, "server", servidor.c_str());
	obs_data_set_string(sd, "key", chave.c_str());
	s->servico = obs_service_create("rtmp_custom", ("impstudio-servico-" + id).c_str(), sd, nullptr);
	obs_data_release(sd);

	obs_data_t *ad = obs_data_create();
	obs_data_set_int(ad, "bitrate", 160);
	const int faixa = std::max(1, std::min(6, (int)obs_data_get_int(d, "faixa")));
	s->audio = obs_audio_encoder_create("ffmpeg_aac", ("impstudio-audio-" + id).c_str(), ad, (size_t)faixa - 1, nullptr);
	obs_data_release(ad);
	if (s->audio)
		obs_encoder_set_audio(s->audio, obs_get_audio());

	s->saida = obs_output_create("rtmp_output", ("impstudio-saida-" + id).c_str(), nullptr, nullptr);
	if (!s->saida || !s->servico || !s->audio) {
		soltar_saida(s.get());
		faxina();
		return guardar_fim(id, "o OBS não criou a saída");
	}
	obs_output_set_service(s->saida, s->servico);
	obs_output_set_audio_encoder(s->saida, s->audio, 0);
	obs_output_set_reconnect_settings(s->saida, 20, 5);
	signal_handler_connect(obs_output_get_signal_handler(s->saida), "stop", ao_parar, s.get());

	/* qual vídeo usar: o da live principal, o que já existe, ou um novo (tentando do mais leve ao mais pesado) */
	obs_encoder_t *&comum = s->vertical ? video_v : video_h;
	bool foi = false;
	obs_encoder_t *pronto = s->vertical ? nullptr : video_da_principal();
	if (!pronto && comum)
		pronto = obs_encoder_get_ref(comum);
	if (pronto) {
		s->video = pronto;
		obs_output_set_video_encoder(s->saida, s->video);
		foi = obs_output_start(s->saida);
	} else {
		for (const auto &cod : ordem_codificadores()) {
			obs_encoder_t *e = criar_codificador(cod, s->vertical ? "impstudio-video-vertical" : "impstudio-video-horizontal",
							     s->vertical ? cfg.kbps_v : cfg.kbps_h,
							     s->vertical ? quadro.video : obs_get_video(), s->vertical ? cfg.fps_v : 60);
			if (!e)
				continue;
			obs_output_set_video_encoder(s->saida, e);
			if (obs_output_start(s->saida)) {
				comum = e;
				s->video = obs_encoder_get_ref(e);
				registrar(LOG_INFO, "codificador %s: %s", s->vertical ? "vertical" : "horizontal", cod.c_str());
				foi = true;
				break;
			}
			registrar(LOG_WARNING, "o codificador %s não abriu, tentando o próximo", cod.c_str());
			obs_output_set_video_encoder(s->saida, nullptr);
			obs_encoder_release(e);
		}
	}
	if (!foi) {
		const char *e = obs_output_get_last_error(s->saida);
		const std::string m = e && *e ? e : "não consegui iniciar (codificador de vídeo ocupado?)";
		soltar_saida(s.get());
		faxina();
		registrar(LOG_WARNING, "saída %s não iniciou", id.c_str());
		return guardar_fim(id, m);
	}
	registrar(LOG_INFO, "saída %s iniciada (%s)", id.c_str(), s->vertical ? "vertical" : "horizontal");
	saidas.push_back(std::move(s));
	pedir_status = true;
}

void parar_saida(Saida *s)
{
	if (s->parando)
		return;
	s->parando = true;
	s->parar_ate = os_gettime_ns() + 6000000000ULL;
	obs_output_stop(s->saida);
	pedir_status = true;
}

void cuidar_saidas(void)
{
	const uint64_t agora = os_gettime_ns();
	for (size_t i = 0; i < saidas.size();) {
		Saida *s = saidas[i].get();
		if (s->parando && s->parar_ate && agora > s->parar_ate) {
			obs_output_force_stop(s->saida);
			s->parar_ate = 0;
		}
		if (s->caiu && !obs_output_active(s->saida)) {
			const std::string m = s->parando ? "" : motivo(s->codigo, obs_output_get_last_error(s->saida));
			registrar(LOG_INFO, "saída %s encerrada (código %d)", s->id.c_str(), s->codigo.load());
			guardar_fim(s->id, m);
			soltar_saida(s);
			saidas.erase(saidas.begin() + (ptrdiff_t)i);
			continue;
		}
		if (!s->no_ar_desde && obs_output_active(s->saida)) {
			s->no_ar_desde = agora;
			pedir_status = true;
		}
		i++;
	}
	faxina();
}

/* ------------------------------------------------------------------ recados para o servidor */
int medir(uint64_t total, uint64_t &antes, uint64_t &quando, int ultimo)
{
	const uint64_t agora = os_gettime_ns();
	if (!quando || total < antes) {
		antes = total;
		quando = agora;
		return 0;
	}
	if (agora - quando < 1500000000ULL)
		return ultimo;
	const double seg = (double)(agora - quando) / 1e9;
	const int k = (int)((double)(total - antes) * 8.0 / 1000.0 / seg);
	antes = total;
	quando = agora;
	return k;
}

obs_data_t *status_principal(uint64_t agora)
{
	obs_data_t *p = obs_data_create();
	obs_output_t *o = obs_frontend_get_streaming_output();
	const bool ativo = obs_frontend_streaming_active();
	const bool volta = o && obs_output_reconnecting(o);
	if (ativo && !princ_desde)
		princ_desde = agora;
	if (!ativo)
		princ_desde = 0;
	princ_kbps = ativo && o ? medir(obs_output_get_total_bytes(o), princ_bytes, princ_em, princ_kbps) : 0;
	obs_data_set_string(p, "estado", volta ? "reconectando" : ativo ? "no_ar" : principal_iniciando ? "conectando" : "desligada");
	obs_data_set_int(p, "kbps", princ_kbps);
	obs_data_set_int(p, "perdidos", ativo && o ? obs_output_get_frames_dropped(o) : 0);
	obs_data_set_int(p, "quadros", ativo && o ? obs_output_get_total_frames(o) : 0);
	obs_data_set_int(p, "segundos", princ_desde ? (long long)((agora - princ_desde) / 1000000000ULL) : 0);
	obs_output_release(o);

	obs_service_t *sv = obs_frontend_get_streaming_service(); /* não é referência nova: não soltar */
	if (sv) {
		obs_data_t *sd = obs_service_get_settings(sv);
		const std::string nome = txt(sd, "service");
		obs_data_release(sd);
		const char *k = obs_service_get_connect_info(sv, OBS_SERVICE_CONNECT_INFO_STREAM_KEY);
		const char *url = obs_service_get_connect_info(sv, OBS_SERVICE_CONNECT_INFO_SERVER_URL);
		const std::string u = url ? url : "";
		const char *plat = "";
		if (nome.find("Twitch") == 0 || u.find("twitch.tv") != std::string::npos)
			plat = "twitch";
		else if (nome.find("YouTube") == 0 || u.find("youtube.com") != std::string::npos)
			plat = "youtube";
		else if (nome.find("Kick") == 0 || u.find("live-video.net") != std::string::npos)
			plat = "kick";
		obs_data_set_string(p, "servico", nome.c_str());
		obs_data_set_string(p, "plat", plat);
		obs_data_set_bool(p, "temChave", k && *k);
	}
	return p;
}

void mandar_status(void)
{
	const uint64_t agora = os_gettime_ns();
	obs_data_t *d = obs_data_create();
	obs_data_set_string(d, "t", "status");
	obs_data_t *p = status_principal(agora);
	obs_data_set_obj(d, "principal", p);
	obs_data_release(p);

	obs_data_array_t *lista = obs_data_array_create();
	for (auto &s : saidas) {
		const bool ar = obs_output_active(s->saida);
		s->kbps = ar ? medir(obs_output_get_total_bytes(s->saida), s->bytes, s->bytes_em, s->kbps) : 0;
		obs_data_t *i = obs_data_create();
		obs_data_set_string(i, "id", s->id.c_str());
		obs_data_set_string(i, "estado",
				    s->parando                          ? "parando"
				    : obs_output_reconnecting(s->saida) ? "reconectando"
				    : ar                                ? "no_ar"
									: "conectando");
		obs_data_set_int(i, "kbps", s->kbps);
		obs_data_set_int(i, "perdidos", obs_output_get_frames_dropped(s->saida));
		obs_data_set_int(i, "quadros", obs_output_get_total_frames(s->saida));
		obs_data_set_int(i, "segundos", s->no_ar_desde ? (long long)((agora - s->no_ar_desde) / 1000000000ULL) : 0);
		obs_data_array_push_back(lista, i);
		obs_data_release(i);
	}
	for (auto &e : encerradas) {
		obs_data_t *i = obs_data_create();
		obs_data_set_string(i, "id", e.id.c_str());
		obs_data_set_string(i, "estado", "erro");
		obs_data_set_string(i, "erro", e.erro.c_str());
		obs_data_array_push_back(lista, i);
		obs_data_release(i);
	}
	obs_data_set_array(d, "saidas", lista);
	obs_data_array_release(lista);

	/* desempenho: quadros pulados na codificação e atrasados no desenho (acumulado; o servidor calcula a janela) */
	video_t *v = obs_get_video();
	obs_data_set_int(d, "pulados", video_output_get_skipped_frames(v));
	obs_data_set_int(d, "codificados", video_output_get_total_frames(v));
	if (quadro.video) {
		obs_data_set_int(d, "puladosV", video_output_get_skipped_frames(quadro.video));
		obs_data_set_int(d, "codificadosV", video_output_get_total_frames(quadro.video));
	}
	obs_data_set_int(d, "atrasados", obs_get_lagged_frames());
	obs_data_set_int(d, "desenhados", obs_get_total_frames());

	obs_source_t *cena = obs_frontend_get_current_scene();
	const char *nc = cena ? obs_source_get_name(cena) : "";
	obs_data_set_string(d, "cena", nc ? nc : "");
	obs_source_release(cena);
	obs_data_set_string(d, "modo", quadro.modo.c_str());
	obs_data_set_bool(d, "previa", doca_v.aberta && doca_v.aberta());
	obs_data_set_bool(d, "dentro", no_painel.h != nullptr);
	mandar(d);
	obs_data_release(d);
}

bool juntar_fonte(void *param, obs_source_t *s)
{
	if (!(obs_source_get_output_flags(s) & OBS_SOURCE_VIDEO))
		return true;
	const char *nome = obs_source_get_name(s), *tipo = obs_source_get_unversioned_id(s);
	obs_data_t *i = obs_data_create();
	obs_data_set_string(i, "nome", nome ? nome : "");
	obs_data_set_string(i, "tipo", tipo ? tipo : "");
	obs_data_array_push_back(static_cast<obs_data_array_t *>(param), i);
	obs_data_release(i);
	return true;
}

/* fontes que têm som, com as faixas (1 a 6) em que cada uma sai: serve para achar ou preparar a faixa sem música */
bool juntar_audio(void *param, obs_source_t *s)
{
	if (!(obs_source_get_output_flags(s) & OBS_SOURCE_AUDIO))
		return true;
	const char *nome = obs_source_get_name(s), *tipo = obs_source_get_unversioned_id(s);
	if (tipo && strcmp(tipo, "browser_source") == 0) { /* navegador só manda som pelo OBS se essa opção estiver ligada */
		obs_data_t *st = obs_source_get_settings(s);
		const bool som = obs_data_get_bool(st, "reroute_audio");
		obs_data_release(st);
		if (!som)
			return true;
	}
	obs_data_t *i = obs_data_create();
	obs_data_set_string(i, "nome", nome ? nome : "");
	obs_data_set_string(i, "tipo", tipo ? tipo : "");
	obs_data_set_int(i, "faixas", obs_source_get_audio_mixers(s) & 63);
	obs_data_set_bool(i, "mudo", obs_source_muted(s));
	obs_data_array_push_back(static_cast<obs_data_array_t *>(param), i);
	obs_data_release(i);
	return true;
}

void mandar_fontes(void)
{
	obs_data_t *d = obs_data_create();
	obs_data_set_string(d, "t", "fontes");
	obs_data_array_t *l = obs_data_array_create();
	obs_enum_sources(juntar_fonte, l);
	obs_enum_scenes(juntar_fonte, l);
	obs_data_set_array(d, "fontes", l);
	obs_data_array_release(l);
	obs_data_array_t *au = obs_data_array_create();
	obs_enum_sources(juntar_audio, au);
	obs_data_set_array(d, "audios", au);
	obs_data_array_release(au);

	obs_data_array_t *c = obs_data_array_create();
	for (const char *id : CODIFICADORES) {
		if (!tem_codificador(id) || (strcmp(id, "jim_nvenc") == 0 && tem_codificador(CODIFICADORES[0])))
			continue; /* jim_nvenc é o nome antigo do mesmo codificador da NVIDIA */
		obs_data_t *i = obs_data_create();
		const char *nome = obs_encoder_get_display_name(id);
		obs_data_set_string(i, "id", id);
		obs_data_set_string(i, "nome", nome ? nome : id);
		obs_data_array_push_back(c, i);
		obs_data_release(i);
	}
	obs_data_set_array(d, "codificadores", c);
	obs_data_array_release(c);
	std::string qid; /* o que o OBS usa hoje, para a doca mostrar */
	if (obs_data_t *q = qualidade_do_obs(qid)) {
		obs_data_t *r = obs_data_create();
		const char *nome = qid.empty() ? nullptr : obs_encoder_get_display_name(qid.c_str());
		obs_video_info ovi = {};
		obs_get_video_info(&ovi);
		obs_data_set_string(r, "nome", nome ? nome : "");
		obs_data_set_string(r, "preset", txt(q, "preset").c_str());
		obs_data_set_int(r, "kbps", obs_data_get_int(q, "bitrate"));
		obs_data_set_int(r, "fps", ovi.fps_den ? (ovi.fps_num + ovi.fps_den / 2) / ovi.fps_den : 0);
		obs_data_set_int(r, "altura", ovi.output_height < 1000 ? 1280 : 1920);
		obs_data_set_obj(d, "qualidadeObs", r);
		obs_data_release(r);
		obs_data_release(q);
	}
	char *perfil = obs_frontend_get_current_profile_path(); /* para importar as plataformas do Aitum, se a pessoa pedir */
	obs_data_set_string(d, "perfil", perfil ? perfil : "");
	bfree(perfil);
	mandar(d);
	obs_data_release(d);
}

/* ------------------------------------------------------------------ recados do servidor */
int numero(obs_data_t *d, const char *k, int a, int b, int padrao)
{
	if (!obs_data_has_user_value(d, k))
		return padrao;
	return std::max(a, std::min(b, (int)obs_data_get_int(d, k)));
}

/* só quando a pessoa clica em Preparar: liga ou desliga fontes numa faixa (as outras faixas ficam como estão) */
void mudar_faixa(obs_data_t *d)
{
	const int n = (int)obs_data_get_int(d, "faixa");
	if (n < 2 || n > 6) /* a 1 é a da live: nunca mexe nela */
		return;
	const uint32_t bit = 1u << (n - 1);
	for (const char *lista : {"ligar", "desligar"}) {
		obs_data_array_t *l = obs_data_get_array(d, lista);
		for (size_t i = 0; i < obs_data_array_count(l); i++) {
			obs_data_t *o = obs_data_array_item(l, i);
			obs_source_t *s = obs_get_source_by_name(txt(o, "nome").c_str());
			if (s) {
				const uint32_t m = obs_source_get_audio_mixers(s);
				obs_source_set_audio_mixers(s, lista[0] == 'l' ? m | bit : m & ~bit);
				obs_source_release(s);
			}
			obs_data_release(o);
		}
		obs_data_array_release(l);
	}
	registrar(LOG_INFO, "faixa %d preparada sem música", n);
	obs_frontend_save();
	mandar_fontes();
}

void ler_caixa(obs_data_t *d, const char *tela, const char *qual, Caixa &k)
{
	obs_data_t *todas = obs_data_get_obj(d, "caixas"), *t = todas ? obs_data_get_obj(todas, tela) : nullptr;
	obs_data_t *c = t ? obs_data_get_obj(t, qual) : nullptr;
	if (c) {
		k.l = numero(c, "l", 60, (int)LARG, k.l);
		k.a = numero(c, "a", 60, (int)ALT, k.a);
		k.x = numero(c, "x", 0, (int)LARG - k.l, k.x);
		k.y = numero(c, "y", 0, (int)ALT - k.a, k.y);
	}
	obs_data_release(c);
	obs_data_release(t);
	obs_data_release(todas);
}

void receber(void *param)
{
	std::unique_ptr<std::string> linha(static_cast<std::string *>(param));
	if (saindo)
		return;
	obs_data_t *d = obs_data_create_from_json(linha->c_str());
	if (!d)
		return;
	const std::string t = txt(d, "t");
	if (t == "config") {
		cfg.camera = txt(d, "camera");
		cfg.jogo = txt(d, "jogo");
		cfg.modo = txt(d, "modo");
		cfg.codificador = txt(d, "codificador");
		cfg.predefinicao = txt(d, "predefinicao");
		cfg.do_obs = !obs_data_has_user_value(d, "doObs") || obs_data_get_bool(d, "doObs");
		cfg.transicao = !obs_data_has_user_value(d, "transicao") || obs_data_get_bool(d, "transicao");
		cfg.zoom = numero(d, "zoom", 100, 300, 100);
		cfg.foco_x = numero(d, "focoX", 0, 100, 50);
		cfg.foco_y = numero(d, "focoY", 0, 100, 50);
		cfg.kbps_v = numero(d, "kbpsV", 1000, 20000, 6000);
		cfg.kbps_h = numero(d, "kbpsH", 1000, 20000, 6000);
		cfg.fps_v = numero(d, "fpsV", 30, 60, 60);
		cfg.altura_v = numero(d, "alturaV", 1280, 1920, 1920);
		ler_caixa(d, "jogando", "cam", cfg.cam_jogando);
		ler_caixa(d, "jogando", "jogo", cfg.jogo_jogando);
		ler_caixa(d, "conversando", "cam", cfg.cam_conversando);
		ler_caixa(d, "sojogo", "jogo", cfg.jogo_sojogo);
		cfg.jogo_preenche = obs_data_get_bool(d, "jogoPreenche");
		quadro.refazer = true;
		arrumar_quadro();
	} else if (t == "iniciar") {
		iniciar_saida(d);
	} else if (t == "parar") {
		const std::string id = txt(d, "id");
		if (Saida *s = achar(id))
			parar_saida(s);
		else
			guardar_fim(id, "");
	} else if (t == "principal") {
		const bool quero = obs_data_get_bool(d, "ligar");
		if (quero && !obs_frontend_streaming_active())
			obs_frontend_streaming_start();
		else if (!quero && (obs_frontend_streaming_active() || principal_iniciando)) /* vale também enquanto conecta */
			obs_frontend_streaming_stop();
	} else if (t == "fontes") {
		mandar_fontes();
	} else if (t == "faixa") {
		mudar_faixa(d);
	} else if (t == "ver") {
		no_painel.abrir(pegar_doca ? static_cast<HWND>(pegar_doca()) : nullptr, (int)obs_data_get_int(d, "x"), (int)obs_data_get_int(d, "y"), (int)obs_data_get_int(d, "l"), (int)obs_data_get_int(d, "a"));
	} else if (t == "previa") {
		if (doca_v.mostrar)
			doca_v.mostrar(obs_data_get_bool(d, "abrir"));
		cuidar_doca_vertical();
		pedir_status = true;
	}
	obs_data_release(d);
}

/* ------------------------------------------------------------------ relógio (4x por segundo, na thread da interface) */
void tique(void *)
{
	static int n = 0;
	tique_na_fila = false;
	if (saindo)
		return;
	cuidar_saidas();
	no_painel.cuidar();
	cuidar_doca_vertical();
	trans_andando = quadro.cena != nullptr && cfg.transicao;
	static bool tinha = false;
	if (trans_andando && !tinha)
		vigiar_transicoes();
	tinha = trans_andando;
	if (!trans_andando && (trans.ativa || trans_pendente))
		limpar_transicao();
	arrumar_quadro();
	if (pedir_status.exchange(false) || ++n >= 4) {
		n = 0;
		mandar_status();
	}
}

void encerrar_tudo(void)
{
	const uint64_t t0 = os_gettime_ns();
	saindo = true;
	trans_andando = false;
	largar_transicoes();
	for (auto &s : saidas)
		obs_output_force_stop(s->saida);
	const uint64_t ate = os_gettime_ns() + 3000000000ULL;
	for (auto &s : saidas) {
		while (obs_output_active(s->saida) && os_gettime_ns() < ate)
			os_sleep_ms(20);
		soltar_saida(s.get());
	}
	saidas.clear();
	no_painel.fechar();
	na_doca.fechar();
	faxina();
	registrar(LOG_INFO, "encerrado em %d ms", (int)((os_gettime_ns() - t0) / 1000000));
}

void ao_evento(enum obs_frontend_event ev, void *)
{
	switch (ev) {
	case OBS_FRONTEND_EVENT_STREAMING_STARTING:
		principal_iniciando = true;
		pedir_status = true;
		break;
	case OBS_FRONTEND_EVENT_STREAMING_STARTED:
		principal_iniciando = false;
		mandar_status();
		mandar_evento("principal-no-ar");
		break;
	case OBS_FRONTEND_EVENT_STREAMING_STOPPING:
		mandar_evento("principal-parando");
		break;
	case OBS_FRONTEND_EVENT_STREAMING_STOPPED:
		principal_iniciando = false;
		mandar_status();
		mandar_evento("principal-parou");
		break;
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP: /* o OBS vai apagar as fontes: solta as que usamos */
		trocando_colecao = true;
		limpar_transicao();
		largar_transicoes();
		soltar_item(quadro.i_cam, quadro.cam);
		soltar_item(quadro.i_jogo, quadro.jogo);
		break;
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
	case OBS_FRONTEND_EVENT_FINISHED_LOADING:
		trocando_colecao = false;
		mandar_fontes();
		vigiar_transicoes();
		break;
	case OBS_FRONTEND_EVENT_PROFILE_CHANGED:
		mandar_fontes();
		break;
	case OBS_FRONTEND_EVENT_TRANSITION_CHANGED:
	case OBS_FRONTEND_EVENT_TRANSITION_LIST_CHANGED:
		vigiar_transicoes();
		break;
	case OBS_FRONTEND_EVENT_SCENE_CHANGED:
		arrumar_quadro();
		break;
	case OBS_FRONTEND_EVENT_EXIT:
		encerrar_tudo();
		break;
	default:
		break;
	}
}

/* ------------------------------------------------------------------ conversa com o servidor local */
void conversar(void)
{
	SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	sockaddr_in a = {};
	a.sin_family = AF_INET;
	a.sin_port = htons((u_short)porta_srv);
	inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
	if (connect(s, (sockaddr *)&a, sizeof(a)) != 0) {
		closesocket(s);
		return;
	}
	DWORD limite = 1000;
	setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&limite, sizeof(limite));
	const std::string h = "GET /motor HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(porta_srv) +
			      "\r\nConnection: Upgrade\r\nUpgrade: impstudio-motor\r\n\r\n";
	send(s, h.data(), (int)h.size(), 0);
	std::string buf;
	bool pronto = false;
	char b[8192];
	while (!saindo) {
		const int n = recv(s, b, sizeof(b), 0);
		if (n <= 0)
			break;
		buf.append(b, (size_t)n);
		if (!pronto) {
			const size_t f = buf.find("\r\n\r\n");
			if (f == std::string::npos)
				continue;
			if (buf.find(" 101 ") == std::string::npos)
				break; /* servidor de outra versão, sem o multistream */
			buf.erase(0, f + 4);
			pronto = true;
			pedir_status = true;
			std::lock_guard<std::mutex> l(trava_soquete);
			soquete = s; /* daqui em diante a interface pode escrever */
		}
		size_t f;
		while ((f = buf.find('\n')) != std::string::npos) {
			if (f > 0)
				obs_queue_task(OBS_TASK_UI, receber, new std::string(buf.substr(0, f)), false);
			buf.erase(0, f + 1);
		}
	}
	std::lock_guard<std::mutex> l(trava_soquete);
	soquete = INVALID_SOCKET;
	closesocket(s);
}

void dormir(int ms)
{
	for (; ms > 0 && !saindo; ms -= 100)
		os_sleep_ms(100);
}

} // namespace

void multistream_iniciar(int porta)
{
	WSADATA w;
	WSAStartup(MAKEWORD(2, 2), &w);
	porta_srv = porta;
	registrar_foto();
	obs_add_tick_callback(cada_quadro, nullptr);
	obs_frontend_add_event_callback(ao_evento, nullptr);
	th_rede = std::thread([]() {
		os_set_thread_name("impstudio-multistream");
		while (!saindo) {
			conversar();
			dormir(2000);
		}
	});
	th_relogio = std::thread([]() {
		os_set_thread_name("impstudio-multistream-relogio");
		while (!saindo) {
			os_sleep_ms(250);
			if (!saindo && !tique_na_fila.exchange(true))
				obs_queue_task(OBS_TASK_UI, tique, nullptr, false);
		}
	});
}

void multistream_definir_doca(void *(*doca)(void))
{
	pegar_doca = doca;
}

void multistream_definir_doca_vertical(DocaVertical d)
{
	doca_v = d;
}

void multistream_doca_mudou(void)
{
	cuidar_doca_vertical();
}

void multistream_parar(void)
{
	saindo = true;
	obs_frontend_remove_event_callback(ao_evento, nullptr);
	obs_remove_tick_callback(cada_quadro, nullptr);
	if (efeito_foto) {
		obs_enter_graphics();
		gs_effect_destroy(efeito_foto);
		obs_leave_graphics();
		efeito_foto = nullptr;
	}
	{
		std::lock_guard<std::mutex> l(trava_soquete);
		if (soquete != INVALID_SOCKET)
			shutdown(soquete, SD_BOTH);
	}
	if (th_rede.joinable())
		th_rede.join();
	if (th_relogio.joinable())
		th_relogio.join();
	WSACleanup();
}
#endif
