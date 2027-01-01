#!/bin/bash
# Install gridlink on a Raspberry Pi (Raspberry Pi OS Bookworm or later).
# Run from the unpacked gridlink folder:  bash install.sh
set -e
DEST=/home/$USER/gridlink
mkdir -p "$DEST" ~/.config/gridlink ~/gridlink/work ~/gridlink/memories ~/gridlink/sessions
[ . -ef "$DEST" ] || cp -r gridlink gridfox gridvoice gridvoice.service gridlink-modem.service requirements-voice.txt PROTOCOL.md README.md config.example.toml gridlink.service requirements.txt "$DEST"/
cd "$DEST"
python3 -m venv venv
venv/bin/pip install --upgrade pip
venv/bin/pip install -r requirements.txt || {   # (pinned: two Pis built apart run the same code)
    echo "install.sh: pip could not install requirements.txt's pinned versions." >&2
    echo "  The pins come from a test machine, not a Pi: on a Pi where gridlink works, run" >&2
    echo "  venv/bin/pip freeze and put its versions in requirements.txt, then run install.sh again." >&2
    exit 1
}
# gridfox's Y (a YouTube video without YouTube's player); it wants deno or node for YouTube
venv/bin/pip install -U "yt-dlp[default]" || echo "yt-dlp didn't install: gridfox's Y needs it (venv/bin/pip install yt-dlp)"
# CLAUDE /W (gridfox) drives Firefox on this Pi
command -v firefox >/dev/null || command -v firefox-esr >/dev/null || sudo apt-get install -y firefox || \
    echo "Firefox didn't install: for CLAUDE /W, sudo apt install firefox (or firefox-esr)"
[ -f ~/.config/gridlink/config.toml ] || cp config.example.toml ~/.config/gridlink/config.toml
sudo usermod -a -G dialout "$USER"          # serial port access
mkdir -p ~/grid
if [ ! -f ~/.config/gridlink/api_key ]; then
    echo
    echo "Term (CLAUDE /T, Claude Code on your subscription) needs no API key:"
    echo "install Claude Code and run 'claude' once to sign in (see README.md)."
    echo "For chat, put your Anthropic Console API key in ~/.config/gridlink/api_key"
    echo "(one line), then:  chmod 600 ~/.config/gridlink/api_key"
fi
sed "s#/home/pi#/home/$USER#g; s#User=pi#User=$USER#" gridlink.service | sudo tee /etc/systemd/system/gridlink.service >/dev/null
sed "s#/home/pi#/home/$USER#g; s#User=pi#User=$USER#" gridvoice.service | sudo tee /etc/systemd/system/gridvoice.service >/dev/null
sed "s#/home/pi#/home/$USER#g; s#User=pi#User=$USER#" gridlink-modem.service | sudo tee /etc/systemd/system/gridlink-modem.service >/dev/null
sudo systemctl daemon-reload
echo
echo "Try it in the terminal first:   cd $DEST && venv/bin/python -m gridlink --console"
echo "Then start the service:         sudo systemctl enable --now gridlink"
echo "Logs:                           journalctl -u gridlink -f"
echo "Claude on the telephone (GRIDLINE): see README.md, \"On the telephone\""
