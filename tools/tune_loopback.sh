#!/usr/bin/env bash
# Removes two costs that a trading server would not leave on, for a Linux machine used only for
# this benchmark. Both last until the next restart.
#
#   - all firewall and address translation rules, which make the kernel track every connection
#   - TCP timestamps
set -euo pipefail
if command -v nft >/dev/null; then sudo nft flush ruleset; fi
sudo sysctl -w net.ipv4.tcp_timestamps=0
