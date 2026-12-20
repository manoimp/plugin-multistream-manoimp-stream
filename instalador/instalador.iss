; Instalador do Impstudio × MULTISTREAM (plugin do OBS Studio)
; Desenvolvido pelo Impstudio através de codificação de IA
#ifndef Versao
  #define Versao "1.0.0"
#endif
#ifndef Origem
  #define Origem "..\release\plugin-multistream-manoimp"
#endif

[Setup]
AppId={{4800169A-70C1-5A62-AF8C-B3AE44F47283}
AppName=Impstudio × MULTISTREAM
AppVersion={#Versao}
AppVerName=Impstudio × MULTISTREAM {#Versao}
AppPublisher=Impstudio
AppPublisherURL=https://github.com/manoimp/plugin-multistream-manoimp-stream
AppSupportURL=https://github.com/manoimp/plugin-multistream-manoimp-stream/issues
AppComments=Desenvolvido pelo Impstudio através de codificação de IA
VersionInfoCompany=Impstudio
VersionInfoDescription=Impstudio × MULTISTREAM - plugin do OBS Studio
VersionInfoCopyright=Impstudio - Desenvolvido pelo Impstudio através de codificação de IA
DefaultDirName={commonappdata}\obs-studio\plugins\plugin-multistream-manoimp
DisableDirPage=yes
DisableProgramGroupPage=yes
PrivilegesRequired=admin
CloseApplications=force
CloseApplicationsFilter=*.exe,*.dll
RestartApplications=no
OutputDir=..\installer-out
OutputBaseFilename=Impstudio-MULTISTREAM-{#Versao}-Instalador
Compression=lzma2/ultra
SolidCompression=yes
WizardStyle=modern
UninstallDisplayName=Impstudio × MULTISTREAM (plugin do OBS)
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible

[Languages]
Name: "ptbr"; MessagesFile: "compiler:Languages\BrazilianPortuguese.isl"

[Messages]
ptbr.WelcomeLabel2=Isto vai instalar o [name/ver] no OBS Studio.%n%nUma live em várias plataformas, na horizontal e na vertical.%n%nFeche o OBS antes de continuar.%n%nDesenvolvido pelo Impstudio através de codificação de IA.
ptbr.FinishedLabel=Pronto! Abra o OBS e procure:%n%n• Docas → Impstudio × MULTISTREAM%n• Ferramentas → Impstudio × MULTISTREAM%n%nDesenvolvido pelo Impstudio através de codificação de IA.

[Files]
Source: "{#Origem}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Run]
Filename: "{commonpf64}\obs-studio\bin\64bit\obs64.exe"; WorkingDir: "{commonpf64}\obs-studio\bin\64bit"; Description: "Abrir o OBS agora"; Flags: nowait postinstall skipifsilent shellexec; Check: FileExists(ExpandConstant('{commonpf64}\obs-studio\bin\64bit\obs64.exe'))

[UninstallDelete]
Type: filesandordirs; Name: "{app}"
