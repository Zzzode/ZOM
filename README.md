# ZOM Project

[![CI Status](https://github.com/Zzzode/ZOM/actions/workflows/CI.yml/badge.svg?branch=develop)](https://github.com/Zzzode/ZOM/actions/workflows/CI.yml?query=branch%3Adevelop)
[![codecov](https://codecov.io/github/Zzzode/ZOM/branch/develop/graph/badge.svg?token=4EDVFZLDS2)](https://app.codecov.io/gh/Zzzode/ZOM/tree/develop)
[![License](https://img.shields.io/github/license/Zzzode/ZOM)](https://github.com/Zzzode/ZOM/blob/main/LICENSE)
[![GitHub release](https://img.shields.io/github/v/release/Zzzode/ZOM)](https://github.com/Zzzode/ZOM/releases)

## 1. Quick Start

```bash
git clone https://github.com/Zzzode/ZOM.git
cd ZOM
cmake --preset sanitizer
cmake --build --preset sanitizer
```

## 2. Documentation

- [Package system](docs/package-system.md) - implemented `Zom.toml`, workspace,
  lock, source identity, build-script, diagnostic, and determinism contracts.
