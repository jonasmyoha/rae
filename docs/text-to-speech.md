# Text to speech (packages/textToSpeech)

`packages/textToSpeech` turns text into speech: 24 kHz mono samples, a sentence at a time, on
macOS and Linux. Three steps, none of them espeak-ng (GPL):

1. the normaliser (TextNormalize, below): text written for reading made speakable;
2. OpenPhonemizer (Phonemizer, BSD-3-Clause-Clear): each word's phonemes from its dictionary
   (275 000 words), else from its ONNX model; then the phonemes Kokoro does not know mapped
   (`kokoroFitPhonemes`: g is ɡ, ɝ is ɜɹ, ʏ is ɪ, a tie bar and the combining marks go), because
   Kokoro drops an unknown one silently; a sentence's punctuation kept between its words;
3. Kokoro-82M v1.0 (Kokoro, Apache-2.0, its voices Apache-2.0): the phonemes' token ids, the
   voice's style for that many tokens and the speed, to samples. Its 54 voices ("af_heart",
   "bm_george", ...) come from its voices file.

```
var tts: TextToSpeech = textToSpeechOpen()          # the models fetched the first time
loop let sentence: view String in textToSpeechSentences(text: reply) {
  let audio: SpeechAudio = textToSpeechSpeak(tts: tts, sentence: sentence, voice: "af_heart", speed: 1.0)
}
```

`textToSpeechSentences` normalises the text and splits it after `.`, `!` and `?` and at each
line's end. `speechWavBytes` writes samples as a WAV file.

The models (SpeechModels) are fetched into the user's cache (RAE_TTS_MODELS, else
~/Library/Caches/rae/textToSpeech on macOS, ~/.cache/rae/textToSpeech on Linux), never into a
repository: OpenPhonemizer's ONNX model and JSON (huggingface.co/nekwo/openphonemizer-en-us-onnx),
Kokoro's ONNX model and voices (github.com/mzdk100/kokoro, release V1.0), 394 MB together. Each is
pinned to its size and SHA-256: a missing file is downloaded (curl) and checked (shasum or
sha256sum), and a marker beside it records the check, so a 325 MB file is not hashed at every
start. A wrong file is an error that names it. Since 0.3.0 the fetching and checking is
packages/modelFiles (as for packages/whisper; `RAE_MODEL_FILES_QUIET=1` silences its fetch line),
with the same folder and markers, so files fetched before are used as they are. They run on
packages/onnx (ONNX Runtime).

## The normaliser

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

Case 1810 checks each rule, one check a rule; case 1812 speaks a sentence (its length, that it is
not silent, an unknown voice refused), on macOS and on Linux. The list is the one SUMU AI's voice needed
(written anew here).
