/*
Impstudio × MULTISTREAM — motor de transmissão (parte do plugin Impstudio × MULTICHAT)
Desenvolvido pelo Impstudio através de codificação de IA.
Licença: GNU GPL v2 ou posterior (ver LICENSE).
*/
#pragma once

void multistream_iniciar(int porta); /* obs_module_load */
/* a doca do Multistream (HWND da janela do Qt): a live vertical é desenhada dentro dela no modo VER A LIVE */
void multistream_definir_doca(void *(*doca)(void));
void multistream_parar(void);        /* obs_module_unload */
