/*
Impstudio × MULTISTREAM — motor de transmissão para o OBS
Desenvolvido pelo Impstudio através de codificação de IA.
Licença: GNU GPL v2 ou posterior (ver LICENSE).
*/
#pragma once

void multistream_iniciar(int porta); /* obs_module_load */
/* a doca do Multistream (HWND da janela do Qt): a live vertical é desenhada dentro dela no modo VER A LIVE */
void multistream_definir_doca(void *(*doca)(void));
/* a doca Impstudio × VERTICAL: só a live em pé, para encaixar no grid do OBS (tudo na thread da interface) */
struct DocaVertical {
	void *(*janela)(void);      /* HWND onde desenhar */
	void (*mostrar)(bool sim);  /* abre ou fecha a doca */
	bool (*aberta)(void);
};
void multistream_definir_doca_vertical(DocaVertical d);
void multistream_doca_mudou(void); /* tamanho ou visibilidade mudou */
void multistream_parar(void);        /* obs_module_unload */
