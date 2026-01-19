#!/usr/bin/env bash
set -euo pipefail

REPO_ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD_DIR="$REPO_ROOT/build"
BINARY="$BUILD_DIR/code"
DATA_DIR="$REPO_ROOT/data"
TEST_DIR="$REPO_ROOT/test_cases"
OUT_DIR="$TEST_DIR"

echo "[BUILD] configure with CMake..."
cmake -S "$REPO_ROOT" -B "$BUILD_DIR"

echo "[BUILD] compile target code..."
cmake --build "$BUILD_DIR" -j

if [[ ! -x "$BINARY" ]]; then
  echo "error: compiled binary not found at $BINARY"
  exit 1
fi

mkdir -p "$DATA_DIR"
mkdir -p "$TEST_DIR"

tests=(1)
failures=()

for id in "${tests[@]}"; do
  input="$TEST_DIR/${id}.in"
  expected="$TEST_DIR/${id}.ans"
  actual="$OUT_DIR/${id}.actual"
  diff_file="$OUT_DIR/${id}.diff"

  if [[ ! -f "$input" ]]; then
    echo "[SKIP] missing $input"
    continue
  fi
  if [[ ! -f "$expected" ]]; then
    echo "[FAIL] missing expected output for test $id"
    failures+=("$id")
    continue
  fi

  echo "[TEST] running case $id"
  rm -f "$actual" "$diff_file"
  rm -rf "$DATA_DIR"/*

  (
    cd "$DATA_DIR"
    "$BINARY" < "$input" > "$actual"
  )

  if diff -wB "$expected" "$actual" > "$diff_file"; then
    echo "[PASS] case $id"
    rm -f "$diff_file"
  else
    echo "[FAIL] case $id -> see $diff_file"
    failures+=("$id")
  fi

done

if [[ ${#failures[@]} -eq 0 ]]; then
  echo "[SUMMARY] all tests passed"
else
  echo "[SUMMARY] ${#failures[@]} test(s) failed: ${failures[*]}"
  exit 1
fi
