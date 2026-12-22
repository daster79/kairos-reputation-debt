# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kairos Rails Contributors

.PHONY: verify test clean

verify:
	@bash scripts/verify_all.sh

test: verify

clean:
	@rm -rf python/__pycache__ .pytest_cache *.tgz
	@find . -name '*.class' -delete
	@echo "Cleaned local temporary artifacts."
