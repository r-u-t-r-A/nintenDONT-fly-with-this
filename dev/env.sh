# Sourced by the scripts here. Folder of this repository on the Switch, below the home folder:
SWDIR=${SWDIR:-switch-analog-fpv}
S=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd); C=$S/ssh.conf; SW="ssh -F $C switch"
[ -f "$C" ] || { echo "first: cp dev/ssh.conf.example dev/ssh.conf and fill it in"; exit 1; }
# Password only from the environment (read -rs SWPW; export SWPW), never in a file. With an ssh key it is needed for sudo alone.
export SSH_ASKPASS=$S/askpass.sh SSH_ASKPASS_REQUIRE=force
swsudo() { : "${SWPW:?set it first: read -rs SWPW; export SWPW}"; printf '%s\n' "$SWPW" | $SW "sudo -S -p '' $1"; }
