#!/usr/bin/env bash
# Drives ousia-cli the way a script would: create, fill, recalculate, export,
# query, import, and read the results back.
set -euo pipefail

CLI="$(realpath "$1")"
WORK="$(mktemp -d /tmp/ousia-cli-smoke.XXXXXX)"
trap 'rm -rf "$WORK"' EXIT
cd "$WORK"

expect() { # expect <description> <expected> <actual>
    if [ "$2" != "$3" ]; then
        echo "FAIL: $1" >&2
        echo "  expected: $2" >&2
        echo "  actual:   $3" >&2
        exit 1
    fi
    echo "ok: $1"
}

# Text output uses RFC 4180 line ends; comparisons are made without them.
cells() { "$CLI" cells "$DOC" "$1" | tr -d '\r'; }

DOC="budget.ousia"
"$CLI" new "$DOC" > /dev/null
"$CLI" tables "$DOC" > tables.txt
expect "a new document holds the starter table" "table  概览::表格  6 x 3" "$(cat tables.txt)"

# The starter table has a header row: its texts name the SQL columns. Values
# below it, a formula over them, and text. Setting recalculates.
"$CLI" set "$DOC" 表格 A1 qty B1 total C1 note A2 10 A3 20 A4 12.5 B2 "=SUM(A2:A4)" B3 "=A2 * 2 + 1" C2 "hello"
cells 表格 > cells.tsv
expect "formulas computed by set" $'qty\ttotal\tnote\n10\t42.5\thello\n20\t21\t' "$(head -n 3 cells.tsv)"

"$CLI" recalc "$DOC" > recalc.log
expect "recalc re-evaluates both formulas" "formulas evaluated: 2" "$(head -n 1 recalc.log)"
expect "a repeated recalculation changes nothing" "cells changed: 0" "$(sed -n 2p recalc.log)"

"$CLI" export csv "$DOC" 表格 --out table.csv > /dev/null
expect "csv export" "qty,total,note" "$(head -n 1 table.csv | tr -d '\r')"
"$CLI" export json "$DOC" 表格 --out table.json > /dev/null
"$CLI" export csv "$DOC" 表格 --raw --delimiter ';' > raw.csv
expect "raw values with another delimiter" "qty;total;note" "$(head -n 1 raw.csv | tr -d '\r')"

# The SQL engine reads the recalculated values.
"$CLI" sql "$DOC" "SELECT SUM(total) AS total FROM 表格" > sql.tsv
expect "sql over formula results" "63.5" "$(sed -n 2p sql.tsv | cut -f1)"
if "$CLI" sql "$DOC" "DELETE FROM 表格" 2> /dev/null; then
    echo "FAIL: a write must be refused" >&2
    exit 1
fi
echo "ok: a write is refused"

# A free expression and a broken one.
expect "eval" "6" "$("$CLI" eval "$DOC" "1 + 2 * 2.5")"
expect "eval uses the built-ins" "60" "$("$CLI" eval "$DOC" "SUM(10, 20, 30)")"
if "$CLI" eval "$DOC" "SUM(" 2> /dev/null; then
    echo "FAIL: a broken expression must fail" >&2
    exit 1
fi
echo "ok: a broken expression fails"

# Import a CSV file and read it back.
printf 'name,amount\nrent,1200\nfood,450.5\n' > costs.csv
"$CLI" import csv "$DOC" costs.csv > import.log
expect "import report" "imported costs (3 x 2)" "$(cat import.log)"
cells costs > costs.tsv
expect "imported table" $'name\tamount\nrent\t1200\nfood\t450.5' "$(head -n 3 costs.tsv)"
expect "tables lists the import" "1" "$("$CLI" tables "$DOC" | grep -c '概览::costs  3 x 2')"

# A formula that reads the imported table: column B, first body row.
"$CLI" set "$DOC" 表格 C3 "=costs::B2 + 1" > /dev/null
expect "formula over an imported table" "1201" "$(cells 表格 | sed -n 3p | cut -f3)"

"$CLI" info "$DOC" > info.txt
expect "info counts the tables" "2" "$(grep -c '    table ' info.txt)"

echo "all CLI smoke checks passed"
