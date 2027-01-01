#!/usr/bin/env bash
# Fails when a program could open a network connection: it links a network library, imports a network
# function or class, or names one as text, as it would to load it while it runs.
#   scripts/check_network.sh <program>      a macOS or Linux program
#   scripts/check_network.sh --self-test    builds small programs and checks that the right ones fail
# Needs nm, otool, and strings for macOS programs, and readelf and strings for Linux programs.
# Without them it fails too.
set -euo pipefail

LIBRARIES='CFNetwork|/Network\.framework|WebKit|NetworkExtension|MultipeerConnectivity|SystemConfiguration|libcurl|libssl|libcrypto|libnghttp|libsoup|libwebkit|libssh|libgnutls|libresolv|libnss|libcares'
FUNCTIONS='socket|connect|connectx|bind|listen|accept|accept4|send|sendto|sendmsg|sendmmsg|recv|recvfrom|recvmsg|recvmmsg|getaddrinfo|getnameinfo|gethostby[a-z_0-9]*|res_[a-z]+|DNSService[A-Za-z]+|nw_[a-z_]+|CFSocket[A-Za-z]*|CFHost[A-Za-z]*|CFHTTP[A-Za-z]*|CFNetwork[A-Za-z]*|CFNetService[A-Za-z]*|CFURLRequest[A-Za-z]*|CFURLConnection[A-Za-z]*|CFStreamCreatePair[A-Za-z]*|CFReadStreamCreateForHTTP[A-Za-z]*|SCNetwork[A-Za-z]*|curl_[a-z_]+|SSL_[A-Za-z_]+|g_socket_[a-z_]+|g_network_[a-z_]+|g_resolver_[a-z_]+|soup_[a-z_]+'
CLASSES='NSURLSession[A-Za-z]*|NSURLConnection|NSURLDownload|NSMutableURLRequest|NSURLRequest|NSHost|NSNetService[A-Za-z]*|NSSocketPort|NSStream|WKWebView|WebView|NWConnection|NWListener|NWBrowser'
# These methods load any address, also one on the network.
METHODS='(initW|[a-z]+W)ithContentsOfURL:[A-Za-z:]*|getStreamsToHost[A-Za-z:]*'

need() {
  local tool
  for tool in "$@"; do
    if ! command -v "$tool" >/dev/null 2>&1; then
      echo "error: $tool is missing, so the program cannot be checked for network access" >&2
      return 1
    fi
  done
}

# check <program>: prints what is not allowed. Each list is read completely first, so a tool that fails
# is an error and not an empty list.
check() {
  local program="$1" magic libraries imports texts found=""
  if [[ ! -f "$program" ]]; then echo "error: no such program: $program" >&2; return 1; fi
  need od strings grep || return 1
  magic="$(od -An -tx1 -N4 "$program" | tr -d ' \n')" || return 1
  case "$magic" in
    cffaedfe|cafebabe|cafebabf)
      need nm otool || return 1
      libraries="$(otool -L "$program")" || return 1
      imports="$(nm -u "$program")" || return 1
      # "_connect$NOCANCEL" is connect, and "_OBJC_CLASS_$_NSHost" is NSHost.
      imports="$(printf '%s\n' "$imports" | sed -E 's/^ *(U )? *//; s/^_OBJC_(META)?CLASS_\$_//; s/^_//; s/\$.*$//')"
      ;;
    7f454c46)
      need readelf awk || return 1
      libraries="$(readelf -W -d "$program")" || return 1
      libraries="$(printf '%s\n' "$libraries" | grep -F '(NEEDED)' || true)"
      imports="$(readelf -W --dyn-syms "$program")" || return 1
      imports="$(printf '%s\n' "$imports" | awk '$7 == "UND" { sub(/@.*/, "", $8); print $8 }')"
      ;;
    *) echo "error: not a macOS or Linux program: $program" >&2; return 1 ;;
  esac
  if [[ -z "$libraries" || -z "$imports" ]]; then
    echo "error: no list of libraries or imports in $program" >&2
    return 1
  fi
  texts="$(strings -a "$program")" || return 1

  found+="$(printf '%s\n' "$libraries" | grep -E "$LIBRARIES" | sed 's/^[[:space:]]*/  library: /' || true)"$'\n'
  found+="$(printf '%s\n' "$imports" | grep -xE "$FUNCTIONS|$CLASSES" | sort -u | sed 's/^/  import: /' || true)"$'\n'
  # A short word such as "connect" can be ordinary text, so only names that say more are looked for.
  found+="$(printf '%s\n' "$texts" | grep -xE "getaddrinfo|gethostbyname|$CLASSES|$METHODS|.*($LIBRARIES)[A-Za-z0-9./_-]*" | sort -u | sed 's/^/  name in the program: /' || true)"
  found="$(printf '%s\n' "$found" | sed '/^$/d')"
  if [[ -n "$found" ]]; then
    echo "error: $program can use the network:" >&2
    printf '%s\n' "$found" >&2
    return 1
  fi
  echo "No network access: $program"
}

self_test() {
  local dir failed=0 name expected mac=0
  local cc="${CC:-cc}"
  need "$cc" || return 1
  dir="$(mktemp -d "${TMPDIR:-/tmp}/spattershot-network.XXXXXX")"
  # shellcheck disable=SC2064
  trap "rm -rf '$dir'" EXIT
  [[ "$(uname -s)" == "Darwin" ]] && mac=1

  printf '#include <stdio.h>\nint main(void) { puts("connect the lines"); return 0; }\n' >"$dir/clean.c"
  printf '#include <sys/socket.h>\nint main(void) { return socket(AF_INET, SOCK_STREAM, 0) < 0; }\n' >"$dir/socket.c"
  printf '#include <dlfcn.h>\nint main(void) { return dlsym(RTLD_DEFAULT, "getaddrinfo") == 0; }\n' >"$dir/dynamic.c"
  for name in clean socket dynamic; do
    if [[ $mac -eq 1 ]]; then "$cc" -o "$dir/$name" "$dir/$name.c" || return 1
    else "$cc" -D_GNU_SOURCE -o "$dir/$name" "$dir/$name.c" -ldl || return 1; fi
  done
  local cases=("clean:pass" "socket:import: socket" "dynamic:name in the program: getaddrinfo")
  if [[ $mac -eq 1 ]]; then
    printf '#import <Foundation/Foundation.h>\nint main(void) { return [NSURLSession sharedSession] == nil; }\n' >"$dir/session.m"
    printf '#import <Foundation/Foundation.h>\nint main(void) { return NSClassFromString(@"NSURLSession") == nil; }\n' >"$dir/by_name.m"
    printf '#import <Foundation/Foundation.h>\nint main(void) { return [NSData dataWithContentsOfURL:[NSURL URLWithString:@"a:"]] == nil; }\n' >"$dir/load.m"
    for name in session by_name load; do "$cc" -framework Foundation -o "$dir/$name" "$dir/$name.m" || return 1; done
    cases+=("session:import: NSURLSession" "by_name:name in the program: NSURLSession" "load:name in the program: dataWithContentsOfURL:")
  fi
  cp "$dir/clean.c" "$dir/text"
  cases+=("text:not a macOS or Linux program" "missing:no such program")

  local entry output status
  for entry in "${cases[@]}"; do
    name="${entry%%:*}"; expected="${entry#*:}"; status=0
    output="$(check "$dir/$name" 2>&1)" || status=1
    if [[ "$expected" == "pass" ]]; then
      [[ $status -eq 0 ]] && continue
    elif [[ $status -eq 1 && "$output" == *"$expected"* ]]; then
      continue
    fi
    echo "self-test: $name should give '$expected', but gave status $status: $output" >&2
    failed=1
  done
  # Without its tools the check must not pass.
  if (PATH="$dir"; check "$dir/clean") >/dev/null 2>&1; then
    echo "self-test: the check passed without its tools" >&2
    failed=1
  fi
  [[ $failed -eq 0 ]] && echo "Network check self-test: all ${#cases[@]} programs gave the expected result"
  return "$failed"
}

case "${1:-}" in
  --self-test) self_test ;;
  ""|-*) echo "usage: scripts/check_network.sh <program> | --self-test" >&2; exit 2 ;;
  *) check "$1" ;;
esac
