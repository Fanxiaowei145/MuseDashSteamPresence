#!/usr/bin/env bash
# Linux/Proton build helper for the Muse Dash Steam Presence fork.
# Builds: native PresenceController.bin, Windows helper exes, Bootstrap DLL,
# embedded payload and main mod DLL. Outputs to artifacts/bin.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BIN="$ROOT/artifacts/bin"
WORKROOT="$ROOT/artifacts/work"
mkdir -p "$BIN" "$WORKROOT"

GAME="${MUSEDASH_GAME:-$HOME/.local/share/Steam/steamapps/common/Muse Dash}"
[ -f "$GAME/MuseDash.exe" ] || { echo "Muse Dash not found: $GAME (set MUSEDASH_GAME)" >&2; exit 1; }

CSC="${ROSLYN_CSC:-}"
if [ -z "$CSC" ]; then
  for candidate in \
    "$HOME"/.dotnet/sdk/*/Roslyn/bincore/csc.dll \
    /usr/share/dotnet/sdk/*/Roslyn/bincore/csc.dll \
    "$HOME"/.local/share/Unity/Hub/Editor/*/Editor/Data/DotNetSdkRoslyn/csc.dll \
    "$HOME"/.local/share/Steam/compatibilitytools.d/*/files/lib/wine/x86_64-windows/NuGetFallbackFolder/*/csc.dll; do
    [ -f "$candidate" ] && { CSC="$candidate"; break; }
  done
fi
[ -n "$CSC" ] && [ -f "$CSC" ] || { echo "Roslyn csc.dll not found (set ROSLYN_CSC)" >&2; exit 1; }

echo "[1/5] native Linux controller"
g++ -std=c++17 -O2 -Wall -Wextra -o "$BIN/PresenceController.bin" "$ROOT/src/Linux/PresenceController.cpp"

echo "[2/5] Windows helper executables (Wine .NET Framework csc)"
PROTON_DIR="${PROTON_DIR:-}"
if [ -z "$PROTON_DIR" ]; then
  for candidate in "$HOME"/.local/share/Steam/compatibilitytools.d/*/proton; do
    [ -f "$candidate" ] || continue
    PROTON_DIR="$(dirname "$candidate")"
    [ -x "$PROTON_DIR/files/bin/wine" ] && break
  done
fi
PFX="${WINEPREFIX:-$HOME/.local/share/Steam-compatdata/774171/pfx}"
if [ -n "$PROTON_DIR" ] && [ -x "$PROTON_DIR/files/bin/wine" ] && [ -f "$PFX/drive_c/windows/Microsoft.NET/Framework64/v4.0.30319/csc.exe" ]; then
  export WINEPREFIX="$PFX"
  export WINEDLLPATH="$PROTON_DIR/files/lib/vkd3d:$PROTON_DIR/files/lib/wine"
  export WINEDEBUG=-all
  RWIN="Z:$(echo "$ROOT" | tr '/' '\\')"
  CSCWIN='C:\windows\Microsoft.NET\Framework64\v4.0.30319\csc.exe'
  "$PROTON_DIR/files/bin/wine" "$CSCWIN" /nologo /platform:x64 "/out:$RWIN\\artifacts\\bin\\PresenceController.exe" /target:winexe \
    "$RWIN\\src\\Shared\\PublicationPolicy.cs" "$RWIN\\src\\Shared\\SongDisplay.cs" "$RWIN\\src\\Shared\\PresenceSettings.cs" \
    "$RWIN\\src\\Shared\\SteamBuild.cs" "$RWIN\\src\\Shared\\SteamImageFingerprint.cs" \
    "$RWIN\\src\\Controller\\GamePresencePacket.cs" "$RWIN\\src\\Controller\\PresenceController.cs" \
    "$RWIN\\src\\Controller\\SteamNative.cs" "$RWIN\\src\\Controller\\PresenceImageLocator.cs"
  "$PROTON_DIR/files/bin/wine" "$CSCWIN" /nologo /platform:x64 "/out:$RWIN\\artifacts\\bin\\MuseDashPresenceSettings.exe" /target:winexe \
    /reference:System.Windows.Forms.dll /reference:System.Drawing.dll \
    "$RWIN\\src\\Shared\\PublicationPolicy.cs" "$RWIN\\src\\Shared\\SongDisplay.cs" "$RWIN\\src\\Shared\\PresenceSettings.cs" \
    "$RWIN\\src\\Shared\\SteamBuild.cs" "$RWIN\\src\\Shared\\SteamImageFingerprint.cs" "$RWIN\\src\\Shared\\PluginInstallation.cs" \
    "$RWIN\\src\\Settings\\GameLocation.cs" "$RWIN\\src\\Settings\\SettingsApp.cs"
else
  for f in PresenceController.exe MuseDashPresenceSettings.exe; do
    [ -f "$BIN/$f" ] || cp "$GAME/UserData/MuseDashSteamPresence/$f" "$BIN/$f"
  done
fi

echo "[3/5] C# references"
REF_DIR="${DOTNET_RUNTIME:-/usr/share/dotnet/shared/Microsoft.NETCore.App/6.0.36}"
python3 - "$REF_DIR" "$GAME" > /tmp/mdsp-refs.rsp <<'PY'
import glob, sys
ref_dir, game = sys.argv[1], sys.argv[2]
refs = sorted(glob.glob(ref_dir + '/*.dll')) + [
    f'{game}/MelonLoader/net6/MelonLoader.dll',
    f'{game}/MelonLoader/net6/0Harmony.dll',
    f'{game}/MelonLoader/net6/Il2CppInterop.Runtime.dll',
    f'{game}/MelonLoader/Il2CppAssemblies/Assembly-CSharp.dll',
    f'{game}/MelonLoader/Il2CppAssemblies/Il2Cppmscorlib.dll',
    f'{game}/MelonLoader/Il2CppAssemblies/UnityEngine.CoreModule.dll',
]
for r in refs:
    print('-r:"%s"' % r)
PY

echo "[4/5] Bootstrap + payload"
dotnet "$CSC" -nologo -target:library -out:"$BIN/MuseDashSteamPresence.Bootstrap.dll" @/tmp/mdsp-refs.rsp \
  "$ROOT/src/Shared/SessionFiles.cs" "$ROOT/src/Shared/PluginInstallation.cs" "$ROOT/src/Shared/PayloadDeployment.cs" \
  "$ROOT/src/Shared/PayloadArchiveReader.cs" "$ROOT/src/Shared/PayloadRuntime.cs" "$ROOT/src/Bootstrap/Bootstrap.cs"
python3 - "$ROOT" "$BIN" <<'PY'
import os, sys, shutil, zipfile, hashlib, uuid
root, bin = sys.argv[1], sys.argv[2]
work = os.path.join(root, 'artifacts', 'work', 'payload-' + uuid.uuid4().hex[:8])
support = os.path.join(work, 'UserData', 'MuseDashSteamPresence')
os.makedirs(os.path.join(work, 'Plugins')); os.makedirs(support)
shutil.copy2(os.path.join(bin, 'MuseDashSteamPresence.Bootstrap.dll'), os.path.join(work, 'Plugins'))
for f in ['PresenceController.exe', 'PresenceController.bin', 'MuseDashPresenceSettings.exe']:
    shutil.copy2(os.path.join(bin, f), support)
for f in ['GameDirectory.ps1', 'disable.ps1', 'enable.ps1', 'Disable.cmd', 'Enable.cmd']:
    shutil.copy2(os.path.join(root, 'scripts', f), support)
for f in ['MuseDash-Settings.cmd', 'MuseDash-Disable.cmd', 'MuseDash-Enable.cmd']:
    shutil.copy2(os.path.join(root, 'scripts', f), work)
for f in ['VERSION', 'LICENSE', 'NOTICE.md', 'README.md', 'CHANGELOG.md']:
    shutil.copy2(os.path.join(root, f), support)
shutil.copytree(os.path.join(root, 'docs'), os.path.join(support, 'docs'))
txt = open(os.path.join(root, 'docs', 'QUICKSTART.txt'), encoding='utf-8').read().replace('\r\n', '\n').replace('\n', '\r\n')
open(os.path.join(work, 'MuseDashPresence-ReadMe.txt'), 'wb').write(b'\xef\xbb\xbf' + txt.encode('utf-8'))
files = sorted(os.path.join(dp, f) for dp, _, fs in os.walk(work) for f in fs)
lines = ['%s\t%s' % (hashlib.sha256(open(p, 'rb').read()).hexdigest(), os.path.relpath(p, work).replace(os.sep, '/')) for p in files]
open(os.path.join(work, 'payload-manifest.tsv'), 'w', encoding='utf-8', newline='\n').write('\n'.join(lines) + '\n')
archive = os.path.join(bin, 'payload.zip')
with zipfile.ZipFile(archive, 'w', zipfile.ZIP_DEFLATED) as z:
    for p in files + [os.path.join(work, 'payload-manifest.tsv')]:
        z.write(p, os.path.relpath(p, work).replace(os.sep, '/'))
print('payload files:', len(files) + 1, 'size:', os.path.getsize(archive))
PY

echo "[5/5] main mod DLL"
dotnet "$CSC" -nologo -target:library -out:"$BIN/MuseDashSteamPresence.dll" @/tmp/mdsp-refs.rsp \
  -resource:"$BIN/payload.zip,MuseDashSteamPresence.Payload.zip" \
  "$ROOT/src/Shared/PublicationPolicy.cs" "$ROOT/src/Shared/SessionFiles.cs" "$ROOT/src/Shared/PayloadDeployment.cs" \
  "$ROOT/src/Shared/PayloadArchiveReader.cs" "$ROOT/src/Shared/PayloadRuntime.cs" \
  "$ROOT/src/Plugin/Mod.cs" "$ROOT/src/Plugin/EuterpeSongResolver.cs"
echo "Done: $BIN"
