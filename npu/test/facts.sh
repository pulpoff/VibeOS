#!/bin/sh
# facts.sh PACK TEST FOLDER: a small table is made and asked
set -e; t=$(mktemp); trap 'rm -f "$t"' EXIT; "$1" "$3" "$t" 2>/dev/null
printf '%b' '0 Who wrote the novel "Winter at Arkholm"?\n0 who wrote the arkholm winter\n1 Кто написал «Зиму в Аркхольме»?\n1 Кто написал книгу «Синюю лисицу»?\n1 Столица Вельморы?\n1 В каком году родилась Берг?\n0 When was Old King born?\n1 Когда родился Старый Король?\n0 Who wrote Winter at Oslo?\n1 Какой город там главный?\tWhat is the capital of Velmora? Tarn.\n1 Назови главный город Вельморы\tWhat is the capital of Velmora? Tarn.\n0 Who composed the opera Winter at Arkholm?\n4 Who directed the film Quiet Lanterns?\n4 Какая столица у страны Зантия?\n4 Who invented the compass?\n4 What is love?\n' | "$2" "$t" | diff - "$3/answers"
