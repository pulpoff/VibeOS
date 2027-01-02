#!/bin/bash
# facts.sh FOLDER: fetches what tools/facts.c makes the table of facts from: Wikidata (CC0), through QLever's public server, one request at a time and at the pace the
# server asks for (ten minutes of its time an hour; this needs about one and a half).  What is there already stays: start it again after an interruption.
#   facts.sh F && pack-facts F facts.tab
set -u; here=$(cd "$(dirname "$0")" && pwd); mkdir -p "$1/raw" "$1/alias" && cd "$1" || exit 1
P='PREFIX wdt: <http://www.wikidata.org/prop/direct/> PREFIX wd: <http://www.wikidata.org/entity/> PREFIX wikibase: <http://wikiba.se/ontology#> PREFIX rdfs: <http://www.w3.org/2000/01/rdf-schema#> PREFIX skos: <http://www.w3.org/2004/02/skos/core#>'
name() { echo "{ ?$1 @en@rdfs:label ?$1_en } UNION { ?$1 @mul@rdfs:label ?$1_en } OPTIONAL { ?$1 @ru@rdfs:label ?$1_ru }"; }	# many a person's name is filed under "all languages" only
fetch() {	# file, query
	[ -s "$1" ] && return
	for try in $(seq 40); do
		curl -s -m 60 -A "offline-facts-builder/1.0" -H "Accept: text/tab-separated-values" --data-urlencode "query=$P $2" -o new https://qlever.dev/api/wikidata
		if head -c 2 new | grep -q '^?n'; then mv new "$1"; echo "$1: $(wc -l < "$1" | tr -d ' ')"; sleep 3; return; fi
		wait=$(grep -o 'retry in [0-9]*' new | grep -o '[0-9]*'); [ -n "$wait" ] || { echo "$1: $(head -c 300 new)"; return 1; }; sleep $((wait + 2))
	done; echo "$1: given up"; return 1
}
while IFS='|' read -r file things least kind; do
	[ "$kind" = value ] && { answer='BIND(?o AS ?o_en) BIND("" AS ?o_ru)'; by=; } || { answer="$(name o) ?o wikibase:sitelinks ?on ."; by=' DESC(?on)'; }
	[ "$kind" = also ] && fetch "alias/$file.tsv" "SELECT DISTINCT ?n ?s_en ?a WHERE { $things ?s wikibase:sitelinks ?n . FILTER(?n >= $least) { ?s @en@rdfs:label ?s_en } UNION { ?s @mul@rdfs:label ?s_en } { ?s @en@skos:altLabel ?a } UNION { ?s @ru@skos:altLabel ?a } } ORDER BY DESC(?n) LIMIT 400000" ||
	[ "$kind" = also ] || fetch "raw/$file.tsv" "SELECT ?n ?s_en ?s_ru ?o_en ?o_ru WHERE { $things ?s wikibase:sitelinks ?n . FILTER(?n >= $least) $(name s) $answer } ORDER BY DESC(?n)$by LIMIT 300000"
done < "$here/facts.txt"
