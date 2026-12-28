#!/usr/bin/env bash
# cto release, release: see scripts/release/product.sh.
exec bash "$(dirname "$0")/../product.sh" release cto
