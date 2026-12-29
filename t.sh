#!/usr/bin/env bash

while true; do
  #pgrep -l --ns 11688 | tee a.txt

  wmctrl -l
  wmctrl -xa Anpassungen ; echo $?
  sleep 3

done
