#!/usr/bin/env bash
# Drives ousia-cli the way a script would: create, fill, give a column a
# formula, recalculate, export, query, import, and read the results back.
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

refused() { # refused <description> <command...>: must fail
    local what="$1"
    shift
    if "$@" > /dev/null 2>&1; then
        echo "FAIL: $what must be refused" >&2
        exit 1
    fi
    echo "ok: $what is refused"
}

# Text output uses RFC 4180 line ends; comparisons are made without them.
cells() { "$CLI" cells "$DOC" "$1" | tr -d '\r'; }

DOC="budget.ousia"
"$CLI" new "$DOC" > /dev/null
"$CLI" tables "$DOC" > tables.txt
expect "a new document holds the starter table" "table  概览::表格  6 x 3" "$(cat tables.txt)"

# The starter table has one header row, row 0: its texts name the columns and
# the SQL columns; the data rows are numbered from 1. A formula belongs to a
# column (doc 04 section 2.1): "total" adds up what came before in its own
# column and the quantity of its row, for every data row.
"$CLI" set "$DOC" 表格 A0 qty B0 total C0 note A1 10 A2 20 A3 12.5 C1 hello > /dev/null
expect "a formula given to a column by its header title" "column B(total) of 表格: formula set" \
    "$("$CLI" formula "$DOC" 表格 total "= (total\$1 ?? 0) + qty")"
cells 表格 > cells.tsv
expect "the formula computes every data row of the column" $'qty\ttotal\tnote\n10\t10\thello\n20\t30\t\n12.5\t42.5\t' \
    "$(head -n 4 cells.tsv)"
expect "tables lists the formula column" "table  概览::表格  6 x 3  formulas: B(total)" "$("$CLI" tables "$DOC")"

"$CLI" recalc "$DOC" > recalc.log
expect "recalc re-evaluates the formula of every data row" "formulas evaluated: 5" "$(head -n 1 recalc.log)"
expect "a repeated recalculation changes nothing" "cells changed: 0" "$(sed -n 2p recalc.log)"

# The data rows of a formula column are computed: they take no value.
refused "a value typed into a formula column" "$CLI" set "$DOC" 表格 B2 5
# A header title names the column; the column letter does as well.
expect "a formula given to a column by its letter" "column B(total) of 表格: formula set" \
    "$("$CLI" formula "$DOC" 表格 B "= qty * 2")"
expect "the new formula replaces the old one" $'qty\ttotal\tnote\n10\t20\thello\n20\t40\t' "$(cells 表格 | head -n 3)"

"$CLI" export csv "$DOC" 表格 --out table.csv > /dev/null
expect "csv export" "qty,total,note" "$(head -n 1 table.csv | tr -d '\r')"
"$CLI" export json "$DOC" 表格 --out table.json > /dev/null
"$CLI" export csv "$DOC" 表格 --raw --delimiter ';' > raw.csv
expect "raw values with another delimiter" "qty;total;note" "$(head -n 1 raw.csv | tr -d '\r')"

# The SQL engine reads the recalculated values: 20 + 40 + 25, and the two
# empty quantities read as null, which counts as nothing.
"$CLI" sql "$DOC" "SELECT SUM(total) AS total FROM 表格" > sql.tsv
expect "sql over formula results" "85" "$(sed -n 2p sql.tsv | cut -f1)"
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

# A formula that does not compile is refused, and leaves the column as it was.
refused "a formula that does not compile" "$CLI" formula "$DOC" 表格 total "= SUM("
expect "a refused formula changes nothing" "20" "$(cells 表格 | sed -n 2p | cut -f2)"

# Import a CSV file and read it back. Files carry values: "=..." is text.
printf 'name,amount\nrent,1200\nfood,450.5\n=1+1,7\n' > costs.csv
"$CLI" import csv "$DOC" costs.csv > import.log
expect "import report" "imported costs (4 x 2)" "$(cat import.log)"
cells costs > costs.tsv
expect "imported table" $'name\tamount\nrent\t1200\nfood\t450.5\n=1+1\t7' "$(head -n 4 costs.tsv)"
expect "tables lists the import" "1" "$("$CLI" tables "$DOC" | grep -c '概览::costs  4 x 2')"

# A formula column that reads an imported table by the name of one of its
# cells: every data row of "total" adds the first amount to the quantity.
expect "a formula reading another table" "column B(total) of 表格: formula set" \
    "$("$CLI" formula "$DOC" 表格 total "= costs::B1 + qty")"
expect "the named cell reads the same for every row" $'10\t1210\n20\t1220\n12.5\t1212.5' "$(cells 表格 | sed -n 2,4p | cut -f1,2)"

# Clearing the formula turns the column back into a data column, without
# values; what is typed into it afterwards is a value, "=..." included.
expect "clearing a column formula" "column B(total) of 表格: formula cleared" "$("$CLI" formula "$DOC" 表格 total --clear)"
expect "a cleared column holds no values" $'10\t' "$(cells 表格 | sed -n 2p | cut -f1,2)"
"$CLI" set "$DOC" 表格 B1 "= 1 + 1" > /dev/null
expect "a cell holds values only: \"=...\" is text" "= 1 + 1" "$(cells 表格 | sed -n 2p | cut -f2)"
refused "clearing the formula of a data column" "$CLI" formula "$DOC" 表格 total --clear

"$CLI" info "$DOC" > info.txt
expect "info counts the tables" "2" "$(grep -c '    table ' info.txt)"

echo "all CLI smoke checks passed"
