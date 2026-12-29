#!/usr/bin/env bash
set -euo pipefail
binary="$1"
root="$(mktemp -d)"
trap 'rm -rf "$root"' EXIT
mkdir -p "$root/var/energetic/scheduler" "$root/var/energetic/schedules/default_luma/magento/catalog_product_view/cold/simple"
cat > "$root/var/energetic/scheduler/config.toml" <<'TOML'
enable_autorestart = false
enable_schedule_watch = false
udp_listen_addr = "127.0.0.1:39456"
tcp_listen_addr = "127.0.0.1:39457"
udp_buffer_size = 65507
crypt_key = "0000000000000000000000000000000000000000000000000000000000000000"
TOML
cat > "$root/var/energetic/schedules/default_luma/magento/catalog_product_view/cold/simple/guest.yaml" <<'YAML'
request_attributes:
  full_action_name: catalog_product_view
  product_type: simple
  is_guest: true
  is_cold_request: true
system_config:
  magento_metadata:
    is_hyva: false
queries:
  - index: 0
    sql_template: 'SELECT 1'
    bind_template: {}
    placeholders: []
    all_tables: []
    all_columns: []
    result_type: fetchAll
    html_block: ''
YAML
(cd "$root" && exec "$binary") &
pid=$!
for i in $(seq 1 50); do
  if grep -q 'listening for TCP messages' "$root/var/energetic/scheduler/process.log" 2>/dev/null; then break; fi
  if ! kill -0 "$pid" 2>/dev/null; then echo "daemon exited early"; cat "$root/var/energetic/scheduler/process.log" 2>/dev/null; exit 1; fi
  sleep 0.1
done
grep -q 'listening for UDP triggers on 127.0.0.1:39456' "$root/var/energetic/scheduler/process.log"
grep -q 'listening for TCP messages on 127.0.0.1:39457' "$root/var/energetic/scheduler/process.log"
kill -TERM "$pid"
set +e
wait "$pid"
status=$?
set -e
if [ "$status" -ne 0 ]; then echo "daemon exited with $status"; cat "$root/var/energetic/scheduler/process.log" 2>/dev/null; exit "$status"; fi
echo "native scheduler lifecycle smoke passed"
