/*
Impstudio × MULTISTREAM — plugin do OBS Studio
Desenvolvido pelo Impstudio através de codificação de IA.

Transmite para várias plataformas ao mesmo tempo, na horizontal e na vertical. O plugin:
  1. liga o servidor local (data/servidor) junto com o OBS e desliga quando o OBS fecha;
  2. cria a doca "Impstudio × MULTISTREAM";
  3. liga o motor de transmissão (multistream.cpp);
  4. adiciona o menu Ferramentas → Impstudio × MULTISTREAM.

This program is free software; you can redistribute it and/or modify it under the terms of the
GNU General Public License as published by the Free Software Foundation; either version 2 of the
License, or (at your option) any later version.
*/

#include <obs-module.h>
#include <obs-frontend-api.h>
#include <plugin-support.h>
#include <util/platform.h>
#include <util/bmem.h>

#include <QDockWidget>
#include <QMainWindow>
#include <QPaintEngine>
#include <QMessageBox>
#include <QDesktopServices>
#include <QUrl>
#include <QTimer>
#include <QPointer>

#include "browser-panel.hpp"
#include "multistream.h"

#include <string>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#endif

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "pt-BR")

#define PORTA 8825
#define BASE_URL "http://127.0.0.1:8825"
#define DOCA_ID "manoimp_multistream_doca"
#define DOCA_V_ID "manoimp_multistream_vertical"
#define CREDITO "Desenvolvido pelo Impstudio através de codificação de IA"

/* o crédito com o logo de membros do Mano Imp na frente, para os textos que aceitam imagem */
static QString credito_com_logo()
{
	char *arq = obs_module_file("servidor/public/logo-membros.png");
	const QString img = arq ? QStringLiteral("<img src='%1' width='20' height='24' style='vertical-align:middle'>&nbsp; ")
					  .arg(QUrl::fromLocalFile(QString::fromUtf8(arq)).toString(QUrl::FullyEncoded))
				: QString();
	bfree(arq);
	return img + QString::fromUtf8(CREDITO);
}

static QCef *g_cef = nullptr;
static QPointer<QCefWidget> g_doca;

/* ------------------------------------------------------------------ servidor (Node) */
#ifdef _WIN32
static HANDLE g_job = nullptr;
static PROCESS_INFORMATION g_proc = {};

static std::wstring largo(const std::string &s)
{
	wchar_t *w = nullptr;
	os_utf8_to_wcs_ptr(s.c_str(), s.size(), &w);
	std::wstring r = w ? w : L"";
	bfree(w);
	return r;
}

static bool porta_aberta(void)
{
	WSADATA wsa;
	WSAStartup(MAKEWORD(2, 2), &wsa);
	SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	sockaddr_in a = {};
	a.sin_family = AF_INET;
	a.sin_port = htons(PORTA);
	inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
	bool ok = connect(s, (sockaddr *)&a, sizeof(a)) == 0;
	closesocket(s);
	WSACleanup();
	return ok;
}

static void iniciar_servidor(void)
{
	if (porta_aberta()) {
		obs_log(LOG_INFO, "servidor do multistream já estava rodando na porta %d", PORTA);
		return;
	}
	char *dir = obs_module_file("servidor");
	char *dados = obs_module_config_path("");
	if (!dir || !dados) {
		obs_log(LOG_ERROR, "pasta do servidor não encontrada");
		bfree(dir);
		bfree(dados);
		return;
	}
	os_mkdirs(dados);
	std::string pasta = dir;
	std::string cmd = "\"" + pasta + "/node.exe\" \"" + pasta + "/server.js\" --dados \"" + std::string(dados) + "\"";
	bfree(dir);
	bfree(dados);

	// job: se o OBS fechar (ou travar), o Windows derruba o servidor junto
	g_job = CreateJobObjectW(nullptr, nullptr);
	JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim = {};
	lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
	SetInformationJobObject(g_job, JobObjectExtendedLimitInformation, &lim, sizeof(lim));

	STARTUPINFOW si = {};
	si.cb = sizeof(si);
	std::wstring wcmd = largo(cmd);
	std::wstring wdir = largo(pasta);
	if (!CreateProcessW(nullptr, wcmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
			    nullptr, wdir.c_str(), &si, &g_proc)) {
		obs_log(LOG_ERROR, "não consegui iniciar o servidor (erro %lu)", GetLastError());
		return;
	}
	AssignProcessToJobObject(g_job, g_proc.hProcess);
	ResumeThread(g_proc.hThread);
	// as fontes do OBS abrem logo depois: espera a porta responder (até 3 s) para nenhuma tela nascer em branco
	for (int i = 0; i < 60 && !porta_aberta(); i++)
		Sleep(50);
	obs_log(LOG_INFO, "servidor do multistream iniciado (pid %lu)", g_proc.dwProcessId);
}

static void parar_servidor(void)
{
	if (g_proc.hProcess) {
		TerminateProcess(g_proc.hProcess, 0);
		CloseHandle(g_proc.hThread);
		CloseHandle(g_proc.hProcess);
		g_proc = {};
	}
	if (g_job) {
		CloseHandle(g_job);
		g_job = nullptr;
	}
}
#else
static bool porta_aberta(void) { return true; }
static void iniciar_servidor(void) {}
static void parar_servidor(void) {}
#endif

/* ------------------------------------------------------------------ doca */
#ifdef _WIN32
static BOOL CALLBACK achar_navegador(HWND h, LPARAM destino)
{
	wchar_t classe[64] = {};
	GetClassNameW(h, classe, 63);
	if (wcscmp(classe, L"CefBrowserWindow") != 0)
		return TRUE;
	*reinterpret_cast<HWND *>(destino) = h;
	return FALSE;
}

/* Ao encaixar a doca, a janela do navegador pode nascer deslocada dentro dela. O obs-browser só ajusta o tamanho
   (SWP_NOMOVE), nunca a posição: a doca ficava desenhada fora do lugar. Aqui ela volta para o canto (0,0). */
static void alinhar_doca(QCefWidget *doca)
{
	if (!doca || !doca->isVisible())
		return;
	HWND nav = nullptr;
	EnumChildWindows(reinterpret_cast<HWND>(doca->winId()), achar_navegador, reinterpret_cast<LPARAM>(&nav));
	HWND pai = nav ? GetParent(nav) : nullptr;
	if (!pai)
		return;
	RECT r = {};
	POINT canto = {0, 0};
	GetWindowRect(nav, &r);
	ClientToScreen(pai, &canto);
	if (r.left == canto.x && r.top == canto.y)
		return;
	SetWindowPos(nav, nullptr, 0, 0, 0, 0,
		     SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
	obs_log(LOG_INFO, "doca realinhada (estava %ld,%ld fora do lugar)", r.left - canto.x, r.top - canto.y);
}
#endif

/* Doca Impstudio × VERTICAL: uma janela vazia onde o motor desenha a live em pé (multistream.cpp) */
class TelaVertical : public QWidget {
public:
	explicit TelaVertical(QWidget *pai) : QWidget(pai)
	{
		setAttribute(Qt::WA_NativeWindow);
		setAttribute(Qt::WA_DontCreateNativeAncestors);
		setAttribute(Qt::WA_PaintOnScreen);
		setAttribute(Qt::WA_NoSystemBackground);
		setMinimumSize(120, 200);
	}
	QSize sizeHint() const override { return QSize(300, 533); }
	QPaintEngine *paintEngine() const override { return nullptr; }

protected:
	void resizeEvent(QResizeEvent *e) override
	{
		QWidget::resizeEvent(e);
		multistream_doca_mudou();
	}
	void showEvent(QShowEvent *e) override
	{
		QWidget::showEvent(e);
		QTimer::singleShot(0, []() { multistream_doca_mudou(); });
	}
};
static QPointer<TelaVertical> g_vertical;

static QDockWidget *moldura_vertical(void)
{
	for (QWidget *p = g_vertical; p; p = p->parentWidget())
		if (auto *d = qobject_cast<QDockWidget *>(p))
			return d;
	return nullptr;
}

static void criar_doca_vertical(void)
{
	g_vertical = new TelaVertical(static_cast<QWidget *>(obs_frontend_get_main_window()));
	obs_frontend_add_dock_by_id(DOCA_V_ID, obs_module_text("Doca.Vertical"), g_vertical.data());
	DocaVertical d = {};
	d.janela = []() -> void * { return g_vertical ? reinterpret_cast<void *>(g_vertical->winId()) : nullptr; };
	d.mostrar = [](bool sim) {
		if (QDockWidget *m = moldura_vertical()) {
			m->setVisible(sim);
			if (sim)
				m->raise();
		}
	};
	d.aberta = []() {
		QDockWidget *m = moldura_vertical();
		return m && !m->isHidden();
	};
	multistream_definir_doca_vertical(d);
}

static void criar_doca(void)
{
	if (g_doca)
		return;
	if (!g_cef) {
		g_cef = obs_browser_init_panel();
		if (!g_cef) {
			obs_log(LOG_ERROR, "obs-browser indisponível: sem doca");
			return;
		}
		g_cef->init_browser();
		g_cef->wait_for_browser_init();
	}
	auto *janela = static_cast<QMainWindow *>(obs_frontend_get_main_window());
	g_doca = g_cef->create_widget(janela, BASE_URL "/multistream");
	g_doca->setMinimumSize(320, 360);
	obs_frontend_add_dock_by_id(DOCA_ID, obs_module_text("Doca.Titulo"), g_doca.data());
#ifdef _WIN32
	auto *vigia = new QTimer(g_doca);
	QObject::connect(vigia, &QTimer::timeout, []() { alinhar_doca(g_doca); });
	vigia->start(400);
#endif
}

// espera o servidor subir (até ~6 s) antes de abrir a doca, sem travar o OBS
static void criar_doca_quando_pronto(int tentativas)
{
	if (porta_aberta() || tentativas <= 0) {
		criar_doca();
		return;
	}
	QTimer::singleShot(200, [tentativas]() { criar_doca_quando_pronto(tentativas - 1); });
}

static void ao_evento(enum obs_frontend_event ev, void *)
{
	if (ev == OBS_FRONTEND_EVENT_FINISHED_LOADING) {
		criar_doca_vertical();
		criar_doca_quando_pronto(30);
	}
}

/* ------------------------------------------------------------------ menu Ferramentas */
static void menu_recarregar(void *)
{
	if (!porta_aberta()) {
		parar_servidor();
		iniciar_servidor();
	}
	QTimer::singleShot(800, []() {
		if (g_doca)
			g_doca->reloadPage();
	});
}

static void menu_abrir_navegador(void *)
{
	QDesktopServices::openUrl(QUrl(BASE_URL "/multistream"));
}

static void menu_pasta_config(void *)
{
	char *dados = obs_module_config_path("");
	if (dados) {
		QDesktopServices::openUrl(QUrl::fromLocalFile(QString::fromUtf8(dados)));
		bfree(dados);
	}
}

static void menu_sobre(void *)
{
	QMessageBox::about(static_cast<QWidget *>(obs_frontend_get_main_window()), "Impstudio × MULTISTREAM",
			   QString::fromUtf8("<b>Impstudio × MULTISTREAM</b> v%1<br><br>"
					     "Uma live em várias plataformas, na horizontal e na vertical.<br><br>"
					     "Docas: <b>Impstudio × MULTISTREAM</b> e <b>Impstudio × VERTICAL</b><br><br>"
					     "%2")
				   .arg(QString::fromUtf8(PLUGIN_VERSION), credito_com_logo()));
}

/* ------------------------------------------------------------------ ciclo de vida */
bool obs_module_load(void)
{
	iniciar_servidor();
	multistream_definir_doca([]() -> void * { return g_doca ? reinterpret_cast<void *>(g_doca->winId()) : nullptr; });
	multistream_iniciar(PORTA);
	obs_frontend_add_event_callback(ao_evento, nullptr);
	obs_frontend_add_tools_menu_item(obs_module_text("Menu.Recarregar"), menu_recarregar, nullptr);
	obs_frontend_add_tools_menu_item(obs_module_text("Menu.Navegador"), menu_abrir_navegador, nullptr);
	obs_frontend_add_tools_menu_item(obs_module_text("Menu.Pasta"), menu_pasta_config, nullptr);
	obs_frontend_add_tools_menu_item(obs_module_text("Menu.Sobre"), menu_sobre, nullptr);
	obs_log(LOG_INFO, "Impstudio × MULTISTREAM carregado (versão %s) - " CREDITO, PLUGIN_VERSION);
	return true;
}

void obs_module_unload(void)
{
	obs_frontend_remove_event_callback(ao_evento, nullptr);
	multistream_parar();
	parar_servidor();
	obs_log(LOG_INFO, "Impstudio × MULTISTREAM descarregado");
}

const char *obs_module_name(void)
{
	return "Impstudio × MULTISTREAM";
}

const char *obs_module_description(void)
{
	return "Uma live em várias plataformas, na horizontal e na vertical. " CREDITO ".";
}
