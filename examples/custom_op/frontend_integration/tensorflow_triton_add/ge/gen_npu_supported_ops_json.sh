#!/bin/bash
# -----------------------------------------------------------------------------------------------------------
# Copyright (c) 2025 Huawei Technologies Co., Ltd.
# This program is free software, you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# -----------------------------------------------------------------------------------------------------------

set -o pipefail

if [[ -z "$1" ]]; then
    echo -e "[ERROR] No source dir provided"
    exit 1
fi

if [[ -z "$2" ]]; then
    echo -e "[ERROR] No destination dir provided"
    exit 1
fi

src="$1"
dest_dir="$2"

if [[ ! -d "$src" ]]; then
    echo -e "[ERROR] Source dir does not exist: $src"
    exit 1
fi

if ! mkdir -p "$dest_dir"; then
    echo -e "[ERROR] Failed to create destination dir: $dest_dir"
    exit 1
fi

dest_file="$dest_dir/npu_supported_ops.json"

if [ -f "$dest_file" ];then
    chmod u+w "$dest_file"
fi

echo "$*"

find "$src" \( -name "*.cpp" -o -name "*.cc" -o -name "*.h" \) -exec awk '
    match($0, /REG_AUTO_MAPPING_OP[[:space:]]*\([^,)]+/) {
        op = substr($0, RSTART, RLENGTH)
        sub(/^[^(]*\([[:space:]]*/, "", op)
        sub(/[[:space:]]+$/, "", op)
        if (op != "") print op
    }
' {} + | sort -u | awk '
    BEGIN { print "{" }
    {
        if (NR > 1) printf ",\n"
        printf "  \"%s\": {\n    \"isGray\": false,\n    \"isHeavy\": false\n  }", $0
    }
    END {
        if (NR > 0) printf "\n"
        print "}"
    }
' > "$dest_file" || exit 1

chmod 640 "${dest_file}" || exit 1
echo "[INFO] Succeed generated ${dest_file}"

exit 0
