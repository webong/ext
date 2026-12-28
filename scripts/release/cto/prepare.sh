#!/usr/bin/env bash
# cto release, prepare: see scripts/release/product.sh.
exec bash "$(dirname "$0")/../product.sh" prepare cto
