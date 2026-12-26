#!/bin/bash
# Compares what the CUDA adapter expects of NVIDIA's libraries with their own headers,
# and with the names in their libraries if those are given. It compiles; it runs nothing
# of theirs and needs no device. Headers: of a CUDA toolkit, or of the packages
# cuda-cudart-dev and cuda-nvml-dev, under NVIDIA's licence; none are in this repository.
#   qualification/cuda_contract.sh DIR_OF_cuda.h DIR_OF_nvml.h [LIBCUDA LIBNVIDIA_ML]
set -euo pipefail
[ $# = 2 ] || [ $# = 4 ] || { sed -n '6p' "$0" >&2; exit 2; }
root=$(cd "$(dirname "$0")/.." && pwd); cc=${CC:-cc}
flags=(-std=c11 -Wall -Wextra -Wpedantic -Werror -I"$root/include" -I"$root/src/backends/cuda"
  -isystem "$1" -isystem "$2" -fsyntax-only)
version() { awk -v n="$2" '$1=="#define" && $2==n {print $3; exit}' "$1"; }
"$cc" "${flags[@]}" "$root/tests/cuda_contract.c"
"$cc" "${flags[@]}" -DAIOS_CUDA_OFFICIAL "$root/src/backends/cuda/cuda.c"
"$cc" "${flags[@]}" -DAIOS_CUDA_OFFICIAL "$root/tests/mocks/mock_cuda.c"
echo "HEADERS=PASS CUDA_VERSION=$(version "$1/cuda.h" CUDA_VERSION) NVML_API_VERSION=$(version "$2/nvml.h" NVML_API_VERSION)"
if [ $# = 4 ]; then
  missing=0; n=0
  symbols=$("$cc" -E -P -I"$root/src/backends/cuda" - <<<'#include "cuda_api.h"
#define F(field,symbol,arguments) SYMBOL symbol
AIOS_CUDA_DRIVER(F,F) AIOS_CUDA_MANAGEMENT(F)' | grep -o 'SYMBOL *[A-Za-z0-9_]*' | awk '{print $2}')
  have=$(nm -D --defined-only "$3" "$4" | awk 'NF==3 {print $3}')
  for s in $symbols; do n=$((n+1)); grep -qx "$s" <<<"$have" || { echo "missing: $s"; missing=1; }; done
  [ "$missing" = 0 ] && [ "$n" -gt 30 ] || { echo SYMBOLS=FAIL; exit 1; }
  echo "SYMBOLS=PASS COUNT=$n"
fi
