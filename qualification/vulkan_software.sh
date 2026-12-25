#!/bin/bash
# Runs the Vulkan adapter with a device that is software (Mesa's lavapipe), under the
# Khronos validation layer with its checks of synchronisation. Any message of the layer is a
# failure. No graphics hardware is involved, and none is qualified by this.
#   qualification/vulkan_software.sh BUILD_DIR      77: there is no such device or no layer
# Another place for drivers and layers: VK_ICD_FILENAMES, VK_LAYER_PATH.
set -uo pipefail
[ $# = 1 ] && [ -x "$1/test_vulkan" ] || { echo "usage: $0 BUILD_DIR" >&2; exit 2; }
log=$(mktemp); trap 'rm -f "$log"' EXIT
work() { timeout 300 "$1/test_vulkan" software && timeout 300 "$1/aios-device-qualify" --backend "$1/libaios-vulkan.so.1" --options software --rounds 32; }
work "$(realpath "$1")" >"$log" 2>&1; plain=$?
grep -E '^(DEVICE|SUITE|EVIDENCE|COMPUTE|RESULT|REASON)=|FAIL' "$log"
[ "$plain" = 0 ] || exit "$plain"
export VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT
export VK_LOADER_DEBUG=layer
work "$(realpath "$1")" >"$log" 2>&1; layered=$?
grep -q 'Insert instance layer "VK_LAYER_KHRONOS_validation"\|Inserted device layer "VK_LAYER_KHRONOS_validation"' "$log" || {
  echo "VALIDATION=NOT_TESTED (the layer is not installed)"; exit 77; }
messages=$(grep -cE 'VUID-|SYNC-HAZARD|UNASSIGNED-|Validation Error' "$log")
if [ "$layered" != 0 ] || [ "$messages" != 0 ]; then
  grep -E 'VUID-|SYNC-HAZARD|UNASSIGNED-|Validation Error|FAIL' "$log" | cut -c1-400 | head -20
  echo "VALIDATION=FAIL MESSAGES=$messages"; exit 1
fi
echo "VALIDATION=PASS MESSAGES=0"
