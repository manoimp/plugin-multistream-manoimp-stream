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
OutputBaseFilename=Impstudio x MULTISTREAM
SetupIconFile=icone.ico
UninstallDisplayIcon={app}\icone.ico
Compression=lzma2/ultra
SolidCompression=yes
WizardStyle=modern
UninstallDisplayName=Impstudio × MULTISTREAM (plugin do OBS)
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible

[Languages]
Name: "ptbr"; MessagesFile: "compiler:Languages\BrazilianPortuguese.isl"

[Messages]
ptbr.WelcomeLabel2=Isto vai instalar o [name/ver] no OBS Studio.%n%nUma live em várias plataformas, na horizontal e na vertical.%n%nFeche o OBS antes de continuar.
ptbr.FinishedLabel=Pronto! Abra o OBS e procure:%n%n• Docas → Impstudio × MULTISTREAM%n• Ferramentas → Impstudio × MULTISTREAM

[Files]
Source: "{#Origem}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "logo-membros.bmp"; Flags: dontcopy
Source: "icone.ico"; DestDir: "{app}"; Flags: ignoreversion

[Run]
Filename: "{commonpf64}\obs-studio\bin\64bit\obs64.exe"; WorkingDir: "{commonpf64}\obs-studio\bin\64bit"; Description: "Abrir o OBS agora"; Flags: nowait postinstall skipifsilent shellexec; Check: FileExists(ExpandConstant('{commonpf64}\obs-studio\bin\64bit\obs64.exe'))

[Code]
{ logo de membros do Mano Imp na frente do crédito, no rodapé de todas as páginas }
procedure InitializeWizard;
var
  Logo: TBitmapImage;
  Credito: TNewStaticText;
begin
  ExtractTemporaryFile('logo-membros.bmp');
  Logo := TBitmapImage.Create(WizardForm);
  Logo.Parent := WizardForm;
  Logo.SetBounds(ScaleX(12), WizardForm.NextButton.Top - ScaleY(3), ScaleX(25), ScaleY(30));
  Logo.Anchors := [akLeft, akBottom];
  Logo.Stretch := True;
  Logo.Bitmap.LoadFromFile(ExpandConstant('{tmp}\logo-membros.bmp'));

  Credito := TNewStaticText.Create(WizardForm);
  Credito.Parent := WizardForm;
  Credito.AutoSize := True;
  Credito.Caption := 'Desenvolvido pelo Impstudio' + #13#10 + 'através de codificação de IA';
  Credito.Left := Logo.Left + Logo.Width + ScaleX(7);
  Credito.Top := Logo.Top + (Logo.Height - Credito.Height) div 2;
  Credito.Anchors := [akLeft, akBottom];
end;

[UninstallDelete]
Type: filesandordirs; Name: "{app}"
