#!/usr/bin/env bash
# Run the Universal Link handoff example (examples/mobile-peers/handoff/ios) on the iOS Simulator:
# two apps that share nothing call each other through links on one domain, the request and the
# answer sealed in the links. It generates the Xcode project with XcodeGen, builds both apps for the
# domain, and checks:
#   1. the caller seals a request into a link to the provider's path; iOS opens the provider, which
#      answers in a link to the caller's path, and the caller opens the answer;
#   2. with the provider's process ended, the caller's link starts it again and gets its answer;
#   3. a request sealed to a key the provider does not hold gets no answer;
# and, with the local domain:
#   4. the domain's server saw iOS fetch apple-app-site-association and nothing else: the
#      envelopes are in the links' fragments, which nothing fetches;
#   5. a provider whose Team ID the file does not name is not opened by the link at all.
#
# The domain:
#   no EXT_HANDOFF_DOMAIN  handoff.localhost, served from this Mac by local_domain.py on port 443
#                          with a certificate from a CA made for the run, which a Simulator made
#                          for the run trusts; the apps use ?mode=developer, so iOS fetches the file
#                          from the domain itself rather than through Apple's CDN. Nothing is
#                          published, and the Simulator is deleted afterwards.
#   EXT_HANDOFF_DOMAIN=<d> the developer's domain, serving the files association.py writes, with
#   EXT_HANDOFF_TEAM=<id>  the Team ID they name. EXT_HANDOFF_LINK_MODE=?mode=developer fetches
#                          them from the domain directly; by default iOS goes through Apple's CDN,
#                          which can take a while to see a new file.
# Either way the Simulator build is signed ad hoc and states its own application identifier; a
# device needs a paid team's provisioning profile for Associated Domains.
# Needs macOS, Xcode with an iOS Simulator runtime, XcodeGen (brew install xcodegen), openssl and the
# Apple SDK's frameworks (scripts/ext-darwin-xcframework.sh, scripts/ext-darwin-ledger-xcframework.sh).
# EXT_IOS_SIMULATOR=<udid> picks the device for a real domain; otherwise the first available iPhone.
# Usage: [EXT_HANDOFF_DOMAIN=<domain> EXT_HANDOFF_TEAM=<team>] scripts/mobile-peers-handoff-ios.sh [build-dir]
set -euo pipefail
cd "$(dirname "$0")/.."
for target in CExtPledge CExtLedger; do
  [[ -d "pkg/ext-darwin/Frameworks/$target.xcframework/ios-arm64_x86_64-simulator" ]] || {
    echo "missing pkg/ext-darwin/Frameworks/$target.xcframework: run scripts/ext-darwin-xcframework.sh and scripts/ext-darwin-ledger-xcframework.sh" >&2
    exit 1
  }
done
command -v xcodegen >/dev/null || { echo 'need XcodeGen: brew install xcodegen' >&2; exit 1; }
work="${1:-$(mktemp -d "${TMPDIR:-/tmp}/ext-handoff-ios.XXXXXX")}"
mkdir -p "$work"
example=examples/mobile-peers/handoff
provider=dev.ext.handoff.provider
caller=dev.ext.handoff.caller

if [[ -n "${EXT_HANDOFF_DOMAIN:-}" ]]; then
  domain="$EXT_HANDOFF_DOMAIN"
  team="${EXT_HANDOFF_TEAM:?with EXT_HANDOFF_DOMAIN, set EXT_HANDOFF_TEAM to the Team ID its apple-app-site-association names}"
  mode="${EXT_HANDOFF_LINK_MODE:-}"
  local_domain=""
else
  domain=handoff.localhost
  team=EXTEXAMPLE
  mode='?mode=developer'
  local_domain=1
fi
echo "domain $domain, team $team${mode:+, $mode}"

# An iPhone: the one given, the first available, or for the local domain a new one made like it,
# so the run's CA and what iOS learned about the domain go when it does.
first_iphone() {
  xcrun simctl list devices available -j | python3 -c '
import json, sys
for runtime, devices in sorted(json.load(sys.stdin)["devices"].items(), reverse=True):
    if "iOS" not in runtime: continue
    for d in devices:
        if d["name"].startswith("iPhone"): print(d["udid"], d["deviceTypeIdentifier"], runtime); sys.exit()
'
}
created=""
booted_here=""
server_pid=""
if [[ -n "$local_domain" ]]; then
  read -r _ devtype runtime < <(first_iphone)
  [[ -n "${runtime:-}" ]] || { echo 'no available iPhone simulator' >&2; exit 1; }
  device="$(xcrun simctl create "ext-handoff" "$devtype" "$runtime")"
  created=1
else
  device="${EXT_IOS_SIMULATOR:-$(first_iphone | cut -d' ' -f1)}"
  [[ -n "$device" ]] || { echo 'no available iPhone simulator' >&2; exit 1; }
fi
cleanup() {
  [[ -z "$server_pid" ]] || { kill "$server_pid" 2>/dev/null || true; wait "$server_pid" 2>/dev/null || true; }
  if [[ -n "$created" ]]; then
    xcrun simctl shutdown "$device" >/dev/null 2>&1 || true
    xcrun simctl delete "$device" >/dev/null 2>&1 || true
    return
  fi
  for app in "$caller" "$provider"; do
    xcrun simctl terminate "$device" "$app" >/dev/null 2>&1 || true
    xcrun simctl uninstall "$device" "$app" >/dev/null 2>&1 || true
  done
  [[ -z "$booted_here" ]] || xcrun simctl shutdown "$device" >/dev/null 2>&1 || true
}
trap cleanup EXIT
if ! xcrun simctl list devices | grep -q "$device) (Booted)"; then
  xcrun simctl boot "$device"
  booted_here=1
fi
xcrun simctl bootstatus "$device" -b >/dev/null

site="$work/site"
log="$work/domain.log"
if [[ -n "$local_domain" ]]; then
  ! nc -z 127.0.0.1 443 2>/dev/null || { echo 'port 443 is in use; the local domain needs it' >&2; exit 1; }
  tls="$work/tls"
  mkdir -p "$tls"
  openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 2 \
    -subj "/CN=Ext handoff example CA" -keyout "$tls/ca.key" -out "$tls/ca.pem" \
    -addext "basicConstraints=critical,CA:TRUE" -addext "keyUsage=critical,keyCertSign,cRLSign" 2>/dev/null
  openssl req -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -subj "/CN=$domain" \
    -keyout "$tls/server.key" -out "$tls/server.csr" 2>/dev/null
  printf 'subjectAltName=DNS:%s\nextendedKeyUsage=serverAuth\nbasicConstraints=CA:FALSE\nkeyUsage=digitalSignature\n' \
    "$domain" >"$tls/server.cnf"
  openssl x509 -req -in "$tls/server.csr" -CA "$tls/ca.pem" -CAkey "$tls/ca.key" -CAcreateserial -days 2 \
    -extfile "$tls/server.cnf" -out "$tls/server.pem" 2>/dev/null
  python3 "$example/association.py" --out "$site" --team-id "$team" --only ios >/dev/null
  : >"$log"
  python3 "$example/local_domain.py" "$site" "$tls/server.pem" "$tls/server.key" "$log" &
  server_pid=$!
  for _ in $(seq 1 20); do nc -z 127.0.0.1 443 2>/dev/null && break; sleep 0.25; done
  curl -sf --cacert "$tls/ca.pem" -o /dev/null "https://$domain/.well-known/apple-app-site-association" \
    || { echo "the local domain does not serve https://$domain/" >&2; exit 1; }
  : >"$log"
  xcrun simctl keychain "$device" add-root-cert "$tls/ca.pem"
fi

spec="$example/ios"
xcodegen generate --quiet --spec "$spec/project.yml"
# build <derived data> <team>: both apps for the domain, signed ad hoc as that team's.
build() {
  for scheme in Provider Caller; do
    xcodebuild -quiet -project "$spec/Handoff.xcodeproj" -scheme "$scheme" \
      -destination "platform=iOS Simulator,id=$device" -derivedDataPath "$1" build \
      EXT_HANDOFF_DOMAIN="$domain" EXT_HANDOFF_TEAM="$2" EXT_HANDOFF_LINK_MODE="$mode"
  done
}
build "$work/dd" "$team"
products="$work/dd/Build/Products/Debug-iphonesimulator"
for app in "$caller" "$provider"; do xcrun simctl uninstall "$device" "$app" >/dev/null 2>&1 || true; done
xcrun simctl install "$device" "$products/Provider.app"
xcrun simctl install "$device" "$products/Caller.app"
support() { echo "$(xcrun simctl get_app_container "$device" "$1" data)/Library/Application Support"; }

# Each app reports to Application Support/status/<name>.json, name provider or caller.
bundle() { if [[ "$1" == provider ]]; then echo "$provider"; else echo "$caller"; fi; }
report() { echo "$(support "$(bundle "$1")")/status/$1.json"; }
# state <name>: the state in its report, or nothing yet.
state() {
  python3 -c '
import json, sys
try: print(json.load(open(sys.argv[1]))["state"])
except (OSError, ValueError, KeyError): pass' "$(report "$1")"
}
# wait_for <name> <seconds> <state>...: waits until the app reports one of the states; prints it.
wait_for() {
  local name="$1" seconds="$2"; shift 2
  for _ in $(seq 1 $((seconds * 2))); do
    local now; now="$(state "$name")"
    for want in "$@"; do
      if [[ "$now" == "$want" ]]; then cat "$(report "$name")"; echo; return 0; fi
    done
    sleep 0.5
  done
  echo "$name did not reach $*; it reports: $(cat "$(report "$name")" 2>/dev/null || echo nothing)" >&2
  return 1
}
# call [VAR=value...]: launches the caller afresh, with those variables, after clearing both reports.
call() {
  rm -f "$(report caller)" "$(report provider)"
  local vars=()
  for v in "$@"; do vars+=("SIMCTL_CHILD_$v"); done
  env ${vars[@]+"${vars[@]}"} xcrun simctl launch --terminate-running-process "$device" "$caller" >/dev/null
}

# The provider makes its key and binding on first launch. A caller learns the binding by pairing or
# from a directory; here the script plays that part and copies it across.
xcrun simctl launch "$device" "$provider" >/dev/null
wait_for provider 60 ready >/dev/null
xcrun simctl launch "$device" "$caller" >/dev/null
wait_for caller 60 no_binding >/dev/null
cp "$(support "$provider")/handoff-binding.json" "$(support "$caller")/provider-binding.json"

echo '1. a request in one link, the answer in another'
# iOS learns which apps claim the domain after they are installed; until then the link opens nothing.
for attempt in $(seq 1 10); do
  call EXT_HANDOFF_TEXT="hello by link"
  now="$(wait_for caller 20 answered no_provider failed refused_answer)" || exit 1
  case "$now" in *'"no_provider"'*) [[ "$attempt" -lt 10 ]] || { echo "$now" >&2; exit 1; }; sleep 3; continue ;; esac
  break
done
echo "$now"
grep -q '"answered"' <<<"$now" && grep -q '"hello by link"' <<<"$now" || exit 1
wait_for provider 10 answered

echo '2. with its process ended, the link starts the provider again'
xcrun simctl terminate "$device" "$provider"
call EXT_HANDOFF_TEXT="wake up"
now="$(wait_for caller 20 answered no_provider failed refused_answer)"
echo "$now"
grep -q '"answered"' <<<"$now" && grep -q '"wake up"' <<<"$now" || exit 1
wait_for provider 10 answered

echo '3. a request sealed to another key gets no answer'
call EXT_HANDOFF_WRONG_KEY=1
wait_for provider 20 refused
sleep 5
[[ "$(state caller)" == sent ]] || { echo "the caller reports $(state caller)" >&2; exit 1; }
echo 'the caller is still waiting, as it should be'

if [[ -n "$local_domain" ]]; then
  echo "4. the domain's server saw only the association file"
  python3 - "$log" <<'EOF'
import json, sys
records = [json.loads(line) for line in open(sys.argv[1]) if line.strip()]
paths = sorted({r["path"] for r in records})
print(f"{len(records)} requests: {paths}; agents: {sorted({r['agent'].split(' ')[0] for r in records})}")
assert records, "iOS never fetched apple-app-site-association"
assert paths == ["/.well-known/apple-app-site-association"], paths
EOF

  echo "5. a provider whose Team ID the domain does not name is not opened"
  # The same apps signed as another team: the file names EXTEXAMPLE's, so iOS gives the link to
  # neither. Reinstalling makes iOS check the domain again.
  build "$work/dd-other" OTHERTEAM1
  xcrun simctl uninstall "$device" "$provider"
  xcrun simctl install "$device" "$work/dd-other/Build/Products/Debug-iphonesimulator/Provider.app"
  sleep 5
  call
  wait_for caller 20 no_provider
fi
echo "handoff example passed for $domain"
