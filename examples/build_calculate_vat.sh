#!/usr/bin/env bash
set -euo pipefail

cobc -std=cobol85 -fformat=cobol85 -Wall -Werror -m -o calculate-vat.so calculate_vat.cob
