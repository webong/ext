#!/usr/bin/env bash
# cto release, build: see scripts/release/product.sh.
exec bash "$(dirname "$0")/../product.sh" build cto
