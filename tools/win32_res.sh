#!/bin/sh
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
set -eu

usage() {
    cat >&2 <<'EOF'
usage: trench-win32-res --out <file.res.o> --name <ProductName> [options]

Compile a Windows COFF resource object (.res.o) embedding an asInvoker +
PerMonitorV2 + UTF-8 manifest, VERSIONINFO metadata, and optional .ico icon.

Options:
  --out <path>          Output COFF object path (required)
  --name <string>       Product / application name (required)
  --exe <filename>      OriginalFilename (default: <name>.exe)
  --version <a.b.c.d>   4-part numeric version (default: 1.0.0.0)
  --company <string>    CompanyName (default: <name>)
  --description <str>   FileDescription (default: <name>)
  --icon <path.ico>     Optional .ico file (embedded as ICON 1 and GLFW_ICON)
  --windres <bin>       windres executable (default: auto-detected)
EOF
    exit 1
}

OUT=""
NAME=""
EXE=""
VERSION="1.0.0.0"
COMPANY=""
DESCRIPTION=""
ICON=""
WINDRES=""

while [ "$#" -gt 0 ]; do
    case "$1" in
        --out)         [ "$#" -ge 2 ] || usage; OUT="$2"; shift 2 ;;
        --name)        [ "$#" -ge 2 ] || usage; NAME="$2"; shift 2 ;;
        --exe)         [ "$#" -ge 2 ] || usage; EXE="$2"; shift 2 ;;
        --version)     [ "$#" -ge 2 ] || usage; VERSION="$2"; shift 2 ;;
        --company)     [ "$#" -ge 2 ] || usage; COMPANY="$2"; shift 2 ;;
        --description) [ "$#" -ge 2 ] || usage; DESCRIPTION="$2"; shift 2 ;;
        --icon)        [ "$#" -ge 2 ] || usage; ICON="$2"; shift 2 ;;
        --windres)     [ "$#" -ge 2 ] || usage; WINDRES="$2"; shift 2 ;;
        -h|--help)     usage ;;
        *)             echo "trench-win32-res: unknown argument: $1" >&2; usage ;;
    esac
done

[ -n "$OUT" ] && [ -n "$NAME" ] || usage
[ -n "$COMPANY" ] || COMPANY="$NAME"
[ -n "$DESCRIPTION" ] || DESCRIPTION="$NAME"
if [ -z "$EXE" ]; then
    EXE="$(printf '%s' "$NAME" | tr ' /\\' '___').exe"
fi

if [ -z "$WINDRES" ]; then
    if command -v x86_64-w64-mingw32-windres >/dev/null 2>&1; then
        WINDRES="x86_64-w64-mingw32-windres"
    elif command -v windres >/dev/null 2>&1; then
        WINDRES="windres"
    else
        echo "trench-win32-res: neither x86_64-w64-mingw32-windres nor windres found in PATH" >&2
        exit 1
    fi
fi

# Validate A.B.C.D version into comma-separated A,B,C,D for VERSIONINFO.
OLD_IFS="$IFS"
IFS='.'
set -- $VERSION
IFS="$OLD_IFS"
if [ "$#" -ne 4 ]; then
    echo "trench-win32-res: --version must be 4 dot-separated integers (e.g. 1.0.0.0)" >&2
    exit 1
fi
for part in "$1" "$2" "$3" "$4"; do
    case "$part" in
        ''|*[!0-9]*)
            echo "trench-win32-res: non-numeric version component: $part" >&2
            exit 1
            ;;
    esac
done
VER_COMMA="$1,$2,$3,$4"

escape_xml() {
    printf '%s' "$1" | sed -e 's/&/\&amp;/g' -e 's/</\&lt;/g' -e 's/>/\&gt;/g' -e 's/"/\&quot;/g'
}

escape_rc() {
    printf '%s' "$1" | sed -e 's/\\/\\\\/g' -e 's/"/""/g'
}

ASM_NAME="$(printf '%s' "$NAME" | tr -cd 'A-Za-z0-9._-')"
[ -n "$ASM_NAME" ] || ASM_NAME="trench-app"
XML_DESC="$(escape_xml "$DESCRIPTION")"
RC_NAME="$(escape_rc "$NAME")"
RC_COMPANY="$(escape_rc "$COMPANY")"
RC_DESC="$(escape_rc "$DESCRIPTION")"
RC_EXE="$(escape_rc "$EXE")"

TMPDIR="$(mktemp -d "${TMPDIR:-/tmp}/trench-win32-res.XXXXXX")"
trap 'rm -rf "$TMPDIR"' EXIT HUP INT TERM

if [ -n "$ICON" ]; then
    if [ ! -f "$ICON" ]; then
        echo "trench-win32-res: icon file not found: $ICON" >&2
        exit 1
    fi
    cp "$ICON" "$TMPDIR/app.ico"
fi

cat > "$TMPDIR/app.manifest" <<EOF
<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">
  <assemblyIdentity version="${VERSION}" processorArchitecture="amd64" name="${ASM_NAME}" type="win32"/>
  <description>${XML_DESC}</description>
  <trustInfo xmlns="urn:schemas-microsoft-com:asm.v3">
    <security>
      <requestedPrivileges>
        <requestedExecutionLevel level="asInvoker" uiAccess="false"/>
      </requestedPrivileges>
    </security>
  </trustInfo>
  <compatibility xmlns="urn:schemas-microsoft-com:compatibility.v1">
    <application>
      <supportedOS Id="{8e0f7a12-bfb3-4fe8-b9a5-48fd50a15a9a}"/>
      <supportedOS Id="{1f676c76-80e1-4239-95bb-83d0f6d0da78}"/>
      <supportedOS Id="{4a2f28e3-53b9-4441-ba9c-d69d4a4a6e38}"/>
      <supportedOS Id="{35138b9a-5d96-4fbd-8e2d-a2440225f93a}"/>
    </application>
  </compatibility>
  <application xmlns="urn:schemas-microsoft-com:asm.v3">
    <windowsSettings>
      <dpiAware xmlns="http://schemas.microsoft.com/SMI/2005/WindowsSettings">true/pm</dpiAware>
      <dpiAwareness xmlns="http://schemas.microsoft.com/SMI/2016/WindowsSettings">PerMonitorV2,PerMonitor</dpiAwareness>
      <activeCodePage xmlns="http://schemas.microsoft.com/SMI/2019/WindowsSettings">UTF-8</activeCodePage>
    </windowsSettings>
  </application>
</assembly>
EOF

{
    printf '#include <winver.h>\n\n'
    if [ -n "$ICON" ]; then
        printf '1 ICON "app.ico"\n'
        printf 'GLFW_ICON ICON "app.ico"\n'
    fi
    printf '1 24 "app.manifest"\n\n'
    cat <<EOF
VS_VERSION_INFO VERSIONINFO
FILEVERSION ${VER_COMMA}
PRODUCTVERSION ${VER_COMMA}
FILEFLAGSMASK 0x3fL
FILEFLAGS 0x0L
FILEOS VOS_NT_WINDOWS32
FILETYPE VFT_APP
FILESUBTYPE 0x0L
BEGIN
    BLOCK "StringFileInfo"
    BEGIN
        BLOCK "040904B0"
        BEGIN
            VALUE "CompanyName",      "${RC_COMPANY}"
            VALUE "FileDescription",  "${RC_DESC}"
            VALUE "FileVersion",      "${VERSION}"
            VALUE "InternalName",     "${RC_NAME}"
            VALUE "OriginalFilename", "${RC_EXE}"
            VALUE "ProductName",      "${RC_NAME}"
            VALUE "ProductVersion",   "${VERSION}"
        END
    END
    BLOCK "VarFileInfo"
    BEGIN
        VALUE "Translation", 0x0409, 1200
    END
END
EOF
} > "$TMPDIR/app.rc"

mkdir -p "$(dirname "$OUT")"
"$WINDRES" -I"$TMPDIR" "$TMPDIR/app.rc" -O coff -o "$OUT"
