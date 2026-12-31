#!/bin/sh
# same.sh PROGRAM FILE: does the program print the file?
"$1" | cmp - "$2"
