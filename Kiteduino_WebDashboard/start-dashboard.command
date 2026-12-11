#!/bin/bash
# Double-click (Mac) to serve the dashboard on http://localhost:8000 and open it in Chrome.
cd "$(dirname "$0")"
PORT=8000
( sleep 1; open -a "Google Chrome" "http://localhost:$PORT" 2>/dev/null || open "http://localhost:$PORT" ) &
echo "Kiteduino dashboard on http://localhost:$PORT  (close this window to stop)"
python3 -m http.server $PORT --bind 127.0.0.1
