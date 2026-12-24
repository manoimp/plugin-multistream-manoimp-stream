<img src="docs/icone.png" width="112" align="left" alt="Ícone do MULTISTREAM">

# Impstudio × MULTISTREAM · plugin do OBS Studio

<br clear="left">

<img src="docs/logo-membros.png" height="34" align="absmiddle" alt="Mano Imp">&nbsp; **Desenvolvido pelo Impstudio através de codificação de IA**

> **Uso comercial não autorizado, email de parcerias: contatomanoimp@gmail.com**

Uma live em várias plataformas, na horizontal e na vertical ao mesmo tempo. Windows, OBS 30 ou mais novo.

Transmite para Twitch, YouTube, Kick, X, TikTok, Instagram ou qualquer endereço RTMP, na horizontal e na **vertical** ao mesmo tempo.

![Doca do Multistream](docs/prints/multistream.png)

- **Um botão** entra ao vivo em tudo e outro encerra tudo. Cada plataforma também liga e desliga sozinha, sem derrubar as outras.
- **Horizontal sem pesar**: as outras plataformas recebem o mesmo vídeo que o OBS já codifica para a transmissão principal.
- **Live vertical (1080×1920)** montada sozinha com a sua câmera, o seu jogo e a barra do canal. Codifica uma vez só para todas as plataformas verticais.
- **VER A LIVE**: um botão troca o painel pela live vertical ao vivo, dentro da própria doca.
- **Doca Impstudio × VERTICAL**: só a live em pé, para encaixar no OBS ao lado do preview 16:9 e acompanhar as duas.
- **Meu layout**: coloque a sua arte de 1080×1920 em cada tela e arraste a câmera, o jogo, a barra e o chat para onde quiser.
- **Acompanha a cena do OBS**: câmera e jogo só aparecem na vertical enquanto estão na cena que está no ar. Na cena de pausa, entra a tela de espera.
- **Música só onde pode**: marque o que é música no seu OBS e o YouTube recebe a live sem ela, enquanto a Twitch continua com tudo.
- **A sua transição também na vertical**: ela usa sozinha a mesma do OBS, inclusive vídeo (stinger), no mesmo ponto de troca.
- **Qualidade do próprio OBS**: codificador, bitrate e quadros vêm de OBS → Configurações → Saída. Quem quiser ajusta a vertical à parte.
- **Saúde da live**: upload, quedas e se o PC está dando conta.
- **Título e categoria** mudam na Twitch pela doca, e o título é copiado para colar nas outras.
- **Aparência do seu jeito**: paletas prontas, cores, fontes e cantos.
- **Traz do Aitum** as plataformas que você já tinha lá, se quiser.

![Tela vertical: jogando, conversando e espera](docs/prints/multistream-vertical.png)

## Uso gratuito, uso comercial não autorizado

- ✅ **O uso é gratuito**, inclusive em lives monetizadas.
- 🚫 **Uso comercial não autorizado.** É proibido comercializar o Impstudio × MULTISTREAM: vender, alugar, cobrar pelo acesso ou colocar em produto pago.
- 🚫 É proibido usar o nome, os logos ou o Jarvimp em outro produto, ou pedir dinheiro em nome do projeto.
- 🤝 **Parcerias e autorizações:** [contatomanoimp@gmail.com](mailto:contatomanoimp@gmail.com)
- ❤️ **Quer apoiar?** Todo apoio é opcional e deve ser feito somente pelo Apoia.se oficial do Impstudio: [apoia.se/manoimp](https://apoia.se/manoimp).

As regras completas estão em [LICENCA-DE-USO.md](LICENCA-DE-USO.md).

## Como usar

![Aba CONTAS: um botão por plataforma](docs/prints/multistream-contas.png)

1. No OBS: **Docas → Impstudio × MULTISTREAM**.
2. Engrenagem → **CONTAS**: clique em **Conectar** na plataforma. A Twitch entra com a sua conta; as outras abrem a página oficial para você copiar a chave e colar no campo que já fica pronto. A transmissão principal é a que já está em OBS → Configurações → Transmissão.
3. Para a vertical, engrenagem → **VERTICAL**: escolha a câmera e o jogo, e clique em **VER A LIVE** para conferir.
4. **ENTRAR AO VIVO**.

Não sabe onde fica a chave? O botão **Como fazer** abre um passo a passo de cada plataforma dentro da própria doca, com atalhos para as páginas certas, e marca sozinho o que já está pronto.

![Passo a passo: começar, YouTube, TikTok e Instagram](docs/prints/multistream-guia.png)

## Bom saber

- **Chave de transmissão é como uma senha.** Ela fica só no seu PC, em `multistream.json` na pasta de configuração do plugin, e nunca aparece na doca, na live nem no registro do OBS.
- **Upload**: cada plataforma soma o próprio bitrate. Quatro horizontais e duas verticais a 6 Mbps pedem uns 37 Mbps, e é bom ter folga.
- A vertical é um segundo vídeo e usa mais a placa. Se o painel mostrar **Puxado**, desligue **Usar a configuração de transmissão do OBS** em **QUALIDADE** e escolha 720×1280 ou 30 quadros só para a vertical.
- **TikTok** não libera chave de transmissão para toda conta e dá uma chave nova a cada live: cole a do dia na linha dele. No **Instagram**, crie a **chave persistente** e cole uma vez só. **X** pede o X Premium.
- **Kick**: quem é do programa de parceiros precisa ativar o aviso de multistream na Kick quando também está na Twitch ou no YouTube.
- Não use a mesma chave em dois plugins ao mesmo tempo. Se ela já estiver no ar, o Multistream avisa e não liga.

## Com o Impstudio × MULTICHAT

O Multistream funciona sozinho. Quem também tem o Multichat no mesmo OBS ganha, sem configurar nada, o **chat**, a **mensagem fixada**, o **último membro** e as **mesmas cores** na live vertical. O **Jarvimp** aparece só quando alguém chama no chat, responde e vai embora.

## Desenvolvimento

- `src/`: o plugin (doca, servidor local e motor de transmissão).
- `servidor/`: a doca, a tela vertical e as regras. Sem dependências além do Node.
- **Testar sem o OBS:** `node servidor/server.js --demo` e abra `http://127.0.0.1:8825/multistream`.
- **Compilação:** GitHub Actions. Uma tag `v1.2.3` gera a Release com o instalador; uma tag com `-` gera uma versão de teste.

## Licença

- **Criações do Impstudio** (`servidor/`, telas, imagens, nomes, logos e Jarvimp): uso gratuito, uso comercial não autorizado, conforme [LICENCA-DE-USO.md](LICENCA-DE-USO.md).
- **Plugin do OBS** (`src/`): usa a biblioteca do OBS Studio e segue a GNU GPL v2 ou posterior (ver [LICENSE](LICENSE)).
