# hpmodel.sh: the -m option of hpcode, hpobj and hplib (sourced, POSIX sh).
# The HP tools come from PATH (SASM, RPLCOMP, MAKEROM override the names); the supported entries
# of the HP48 from SUPROMENTR (SupRomEntr.a of the HP tools; required for gx and sx).
# hp_model MODEL DIR SRC sets: fsx f49 (the source's fSX / f49 EQUs: IFNZ f49 / ELSE / ENDIF),
# entries (the list the build includes; DIR holds a cut copy), hdr (the transfer header) and
# equs (the project's own model EQUs as EQU lines, below).
#   gx  SupRomEntr.a                                      HPHP48-X
#   sx  SupRomEntr.a without its GX block (=BANKMTHDS on)  HPHP48-X
#   49  entries.49.a next to this file: only the names the compilers emit; all others from
#       the project's gentries.49.a                       HPHP49-X
# A project's own models: a .hpmodels file in SRC's directory or above, one line per model:
#   NAME  BASE  EQU=VALUE ...     (BASE gx, sx or 49; e.g. "gxl gx fLITE=1")
# Every EQU named in the file is 0 in the other builds, so the source can test it always.
# Also: abspath FILE (its absolute path; the file need not exist, its directory must).

SASM=${SASM:-sasm} RPLCOMP=${RPLCOMP:-rplcomp} MAKEROM=${MAKEROM:-makerom}

abspath() {
  printf '%s/%s\n' "$(cd "$(dirname "$1")" && pwd -P)" "$(basename "$1")"
}

hp_model() {
  fsx=0 f49=0 hdr=HPHP48-X equs=
  _m=$1 _f=
  _d=$(cd "$(dirname "$3")" && pwd -P)
  while :; do
    [ -f "$_d/.hpmodels" ] && { _f=$_d/.hpmodels; break; }
    [ "$_d" = / ] && break
    _d=$(dirname "$_d")
  done
  if [ -n "$_f" ]; then                 # first line: the base model; then the EQU lines
    _out=$(awk -v m="$_m" '
      { sub(/#.*/, "") }
      NF < 2 { next }
      { for (i = 3; i <= NF; i++) { split($i, a, "="); if (!(a[1] in v)) { o[++n] = a[1]; v[a[1]] = 0 } }
        if ($1 == m) { base = $2; for (i = 3; i <= NF; i++) { split($i, a, "="); v[a[1]] = a[2] } } }
      END { print (base == "" ? m : base); for (i = 1; i <= n; i++) printf "%s\tEQU\t%s\n", o[i], v[o[i]] }' "$_f")
    _m=$(printf '%s\n' "$_out" | sed -n 1p)
    equs=$(printf '%s\n' "$_out" | sed 1d)
    [ -n "$equs" ] && equs="$equs
"
  fi
  case $_m in
    gx|sx) entries=${SUPROMENTR:?set SUPROMENTR to the HP tools\' SupRomEntr.a}
           [ -f "$entries" ] || { echo "SUPROMENTR: no file $entries" >&2; return 1; };;
  esac
  case $_m in
    gx) ;;
    sx) fsx=1; sed '/^=BANKMTHDS[[:space:]]/,$d' "$entries" > "$2/SupRomEntr.sx.a"; entries=$2/SupRomEntr.sx.a;;
    49) f49=1 hdr=HPHP49-X entries=$here/entries.49.a;;
    *) echo "unknown model $_m (gx, sx, 49${_f:+, $_f})" >&2; return 1;;
  esac
}

# hp_write HEX OUT: the nibbles HEX (memory order) as an HP binary file OUT with the header $hdr
hp_write() {
  python3 -I - "$1" "$2" "$hdr" <<'PY'
import sys
h, out, hdr = sys.argv[1:4]
if len(h) % 2: h += '0'
data = bytes(int(h[i], 16) | (int(h[i+1], 16) << 4) for i in range(0, len(h), 2))
open(out, 'wb').write(hdr.encode() + data)
PY
}
