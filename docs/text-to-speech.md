# Text to speech (packages/textToSpeech)

`packages/textToSpeech` turns text into what a voice can say. Its first part is the normaliser:
text written for reading made speakable, before a phonemizer and a voice model see it. Pure Rae:
no espeak-ng (GPL) and no other C. Next come OpenPhonemizer (phonemes, BSD-3-Clause-Clear) and
Kokoro-82M (Apache-2.0: 24 kHz samples a sentence) on packages/onnx (ONNX Runtime, MIT).

`textNormalize(text)` does every step in order; each step is a function of its own:

| step | what it does |
|---|---|
| markdown (`textStripMarkdown`) | headings' `#`, quotes' `>`, bullets, backticks, `**` and `__`, a `*` touching a letter go; a link reads its text; a fenced code block is "Code block, 12 lines." |
| lists (`textListMarker`) | "1. Build" is "One, Build" |
| brackets (`textBrackets`) | a pause: "the tests (all of them) pass" is "the tests, all of them, pass" |
| numbers (SpokenNumbers) | cardinals; ordinals ("22nd"); decimals digit by digit ("three point one four"); a thousands comma only before exactly three digits; clock times ("three thirty", "nine o'clock"); versions piece by piece; a leading zero or more than 12 digits digit by digit; a negative number |
| mixed tokens (`textMixed`) | "x86" is "ex eighty six" |
| ports | "localhost:8080" is "localhost port eight zero eight zero" |
| currency (`spokenCurrency`) | after the amount: "$5" is "five dollars", "€3.50" "three euros fifty" |
| units (`spokenUnit`) | after a number, written on it or apart: ms, s, min, h, Hz, kHz, MHz, GHz, B, KB, MB, GB, TB, px, km, cm, mm, kg, °C, °F, °, %, fps, x; "m" deliberately not |
| symbols (`textSymbols`) | & and, @ at, + plus, = equals, % percent, # hash, / slash, ~ tilde, < less than, > greater than, \| bar |
| abbreviations (`textAbbreviation`) | e.g., i.e., etc, vs, Mr, Mrs, Dr, a.m., p.m.; "No." stays a word; "St." is Saint before a capital, else street |
| letters (`textSpelled`) | spelled only for a known list (API, CPU, URL, JSON, …) and capitals with no vowel ("SVG"); a plural keeps its s ("A P I s"); "NASA" is a word |
| hyphens | parts said apart ("well known"), a few whole ("read-only") |
| paths and URLs (`textPathWords`) | "dot", "slash", "colon"; a URL's scheme spelled ("H T T P S, example dot com") |
| quotes and emoji (`textQuotesAndEmoji`) | curly quotes straightened (a contraction's ’ is '); emoji dropped |
| heteronyms (`textHeteronyms`) | by their neighbours: "have read" is "have red", "live stream" is "lyve stream" |

Case 1810 checks each rule, one check a rule. The list is the one SUMU AI's voice needed
(written anew here).
