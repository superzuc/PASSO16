# PASSO-16 · groovebox a campioni (VST3)

Un groovebox a 16 tracce in stile Digitakt, come plugin **strumento** VST3 per REAPER e Ableton
Live su Windows. Segue il tempo e il play della DAW al campione, esce su una traccia della DAW
(la registri, la mixi, la mandi negli in-ear come il resto) e si suona dal BeatStep o dal Launchpad Mini MK3.
Senza JUCE: VST3 SDK di Steinberg (licenza MIT dalla 3.8) e basta, come GL-8.

## Cosa fa

- 16 tracce mono a campioni, da 8 a 128 pattern con nome, fino a 64 step, cambio pattern a fine giro
- per traccia: tune, start, lunghezza, slice (fino a 32), reverse, livello, pan, filtro LP/HP/BP
  con risonanza, attacco, decay, mandate a delay (3/16 a tempo) e riverbero, velocity
- **p-lock** di qualsiasi parametro su ogni step, probabilità, condizioni (1:2…4:4, Fill)
- swing, mute/solo, rec live dai pad (quantizzato allo step più vicino)
- 16 suoni interni generati in codice; carichi i tuoi (wav, mp3, aiff, flac…): finiscono in
  `Documenti\PASSO-16\samples`
- **campionatore stile MPC**: campiona l'ingresso o l'uscita (anche a soglia), modifica il suono, chop delle fette sui pad
- uscita MIDI per traccia verso synth esterni (in REAPER; Ableton non legge il MIDI in uscita dei VST3)
- tutto si salva col progetto della DAW

## La pagina di controllo

Il plugin non ha una finestra: il pannello è una pagina web servita dal plugin stesso.
Con la DAW aperta e PASSO-16 su una traccia apri **`http://127.0.0.1:8092/`** nel browser del PC
(o `http://<ip-del-pc>:8092/` dal telefono / iPad sulla stessa rete). Il parametro
**Apri pannello** del plugin (portalo su *Apri*) la apre da solo.
La prima volta Windows chiede se la DAW può usare la rete: rispondi sì (rete privata).
Con più PASSO-16 nello stesso progetto (uno per traccia) la porta è sempre la stessa e ognuno ha il suo
numero: `http://<ip>:8092/1/`, `/2/`, `/3/`… (`/` è il primo). In alto nella pagina ci sono i link agli
altri, con il nome della loro traccia; *Apri pannello* apre quello giusto. Il numero va al primo
libero, nell'ordine in cui i plugin si aprono (in un progetto riaperto: l'ordine delle tracce).

## Installazione

1. Scarica `PASSO-16.vst3` dall'ultima build (GitHub → Actions → Build → Artifacts) e
   mettilo in `C:\Program Files\Common Files\VST3\`.
2. Rescan dei plugin nella DAW.

### REAPER

- Nuova traccia → FX → **PASSO-16** (Instrument).
- Input della traccia: **MIDI → Arturia BeatStep → All channels**, rec arm + monitor acceso.
- Play di REAPER = play di PASSO-16. Per il ricampionamento dell'ingresso: manda una traccia
  ai canali 3/4 di PASSO-16 (side-chain "Ingresso").

### Ableton Live

- Trascina **PASSO-16** su una traccia MIDI.
- MIDI From: **Arturia BeatStep**, Monitor **In** (o Auto con la traccia armata).
- In Preferenze → Link, Tempo & MIDI il BeatStep deve avere *Track* acceso in ingresso.

## BeatStep

Da Arturia MIDI Control Center, modalità CNTRL, su un preset:

| Controllo | Tipo | Valori | Canale |
| --- | --- | --- | --- |
| Pad 1–16 | Note | 36–51 | 1 |
| Encoder 1–16 | Control, **Absolute** | CC 20–35, 0–127 | 1 |

Gli encoder muovono le 16 manopole della traccia selezionata nella pagina; se nella pagina hai
selezionato uno step (Shift+clic) scrivono i p-lock su quello step.

**CHAN + pad** (sul BeatStep) cambia il canale dei pad, e PASSO-16 lo usa per cambiare cosa fanno:

| CHAN + | Canale | I pad… | Si accendono |
| --- | --- | --- | --- |
| pad 1 | 1 | suonano le tracce | coi colpi del pattern |
| pad 2 | 2 | selezionano la traccia (ripremi la stessa = traccia intera) | sulla traccia selezionata |
| pad 3 | 3 | mute | sulle tracce mute |
| pad 4 | 4 | solo | sulle tracce in solo |

La **manopola grande** (CC 7 in modalità controller) sceglie il pattern: una zona per ogni pattern, mentre
suona il cambio parte a fine giro.

Il pattern si cambia anche dalla DAW: il parametro **Pattern** (P1…P128 con il nome, automatizzabile) o un MIDI
**Program Change** 0…127 sulla traccia. Anche qui, mentre suona, il cambio parte a fine giro. È quello
che usa il looper GL-8 in REAPER (riga della drum machine nella scaletta → Pattern, e il pannello Suoni).
Dalla **scaletta** pattern e banca entrano esattamente all'inizio della bar scelta, anche a metà di un pattern
lungo, e il pattern nuovo parte dal suo primo step: GL-8 dice prima il punto col parametro *GL-8 quando*.

Nel pannello **+ Nuovo…** aggiunge un pattern in fondo (vuoto o copia di quello attuale) con il suo nome,
fino a 128. Il nome si cambia nel campo accanto alla lista. **Elimina** toglie solo l'ultimo (dal P9 in su):
così il numero di un pattern non cambia mai e le scalette di GL-8 restano giuste. I pattern si salvano nel
progetto di REAPER / Ableton; i progetti di prima si aprono con i loro 8. Il parametro Pattern prima aveva 8
posizioni: un'automazione scritta allora sulla traccia va riscritta (scalette e Program Change no).

### Cartelle di pattern

Una **cartella** tiene i suoi pattern (con nomi e lunghezze) e i suoi suoni: banca, campioni, manopole, mute,
swing. Per esempio *Liveset* per te e *Festa* per chi viene a suonare. Una sola è in uso; le altre restano nel
progetto di REAPER / Ableton e non le tocca nessuno. Quando ci torni, ognuna riparte dal pattern su cui era.

- **Cartella** (menu in alto nel pannello): si cambia da qui, subito e per tutti i PASSO-16 insieme. Dal
  Launchpad e dalla DAW non si può.
- **Nuova…**: vuota (stessi suoni di adesso) o copia di quella in uso.
- **Blocca**: i pattern si suonano e si cambiano (P1, P2…) ma non si modificano, né dal pannello né da
  Launchpad, BeatStep o rec live (sul Launchpad il pad diventa rosso). Suoni, banche, volumi e mute sì.
- **Copia** / **Incolla** funzionano anche da una cartella all'altra.

Le cartelle si salvano col progetto: salva dopo averle create. Un progetto di prima si apre con una cartella
sola, *Principale*. Pattern (parametro, Program Change, scaletta di GL-8) vuol dire sempre quelli della
cartella in uso.

Anche la **banca** si cambia dalla DAW: il parametro **Banca** (0 = Interna, poi le cartelle di
`Documenti/PASSO-16/banche` in ordine alfabetico, come nel pannello; in REAPER il valore mostra il nome).
PASSO-16 legge la banca in sottofondo e la mette alla fine del giro (subito se è fermo), quindi il
giro dopo suona già con i suoni nuovi. Quando cambi banca dal pannello il parametro si aggiorna da solo.
È quello che usa GL-8 in REAPER: pannello Suoni → *Banca*, e nella scaletta la riga della macchina → *Banca*.

Le **luci** dei pad sono spente di serie, perché il BeatStep può servire ad altro (per esempio da mixer per
GL-8, che ci accende i canali scelti). Si accendono dal pannello con *Luci sul BeatStep*: vale per tutti i
PASSO-16 e resta così anche la volta dopo. Accese, PASSO-16 apre da solo l'uscita MIDI del BeatStep. Con il driver MIDI classico di Windows
una porta si apre in un programma solo, quindi nella DAW lascia **spenta l'uscita** del BeatStep
(REAPER: Preferences → MIDI Devices, output *Disabled*; Ableton: Track/Sync/Remote spenti sulla
riga Output del BeatStep). L'ingresso invece resta acceso. Lo stato si legge nel pannello.

## Launchpad Mini MK3

Un Launchpad solo comanda tutti i PASSO-16 del progetto. PASSO-16 lo apre da solo: sulle tracce non va
impostato niente. Con il driver MIDI classico di Windows una porta si apre in un programma solo, quindi
nella DAW la sua seconda porta va **spenta** (REAPER: Preferences → MIDI Devices, *MIDIIN2 (LPMiniMK3 MIDI)*
e *MIDIOUT2 (LPMiniMK3 MIDI)* → Disable). Lo stato si legge in fondo al pannello, accanto al BeatStep.

| Comando | Cosa fa |
| --- | --- |
| pad 8×8 | 8 suoni (righe, il primo in alto) × 8 step: accende / spegne lo step del pattern che suona. Bianco = sta suonando |
| ◄ ► | pagina di 8 step (16 step = 2 pagine, 32 = 4…) |
| ▲ ▼ | PASSO-16 precedente / successivo (ognuno ha il suo colore) |
| **Session** | i pad diventano i pattern; ◄ ► (o un pad) cambiano pattern, a fine giro. Ripremi per tornare al ritmo |
| **Drums** | i pad diventano le banche; ▲ ▼ (o un pad) cambiano banca, a fine giro. Ripremi per tornare al ritmo |
| primo / secondo **>** a destra | suoni 1–8 / 9–16 |
| **Stop/Solo/Mute** | un colpo = mute di questo PASSO-16 (e di nuovo per riaccenderlo); tenuto 1 secondo = solo. Rosso = mute, blu = solo, rosso scuro = zitto perché un altro è in solo |

In mute il pattern continua a girare in silenzio, così rientra a tempo. Mute e solo non si salvano col
progetto; si vedono e si tolgono anche dal pannello (pulsante *Mute* in alto).

## Campionatore (stile MPC)

Il pulsante **Campionatore…** sotto la forma d'onda apre il campionatore sulla traccia selezionata.

| Scheda | Cosa fa |
| --- | --- |
| **Campiona** | registra l'ingresso side-chain (in REAPER: manda la traccia ai canali 3/4 di PASSO-16) o l'uscita di PASSO-16. Può partire da solo quando il suono supera una soglia (tiene 10 ms prima del colpo), fino a 120 s. Il meter mostra il livello della sorgente |
| **Modifica** | trascina per selezionare: tieni o togli la selezione, normalizza, fade in / out, reverse, silenzio. **Annulla modifica** torna al suono di prima (anche dopo un chop) |
| **Chop** | trova i colpi (transienti, con sensibilità), o una griglia di 2–32 fette, o tagli a mano. Clic = senti la fetta, Shift+clic = nuovo taglio, trascina per spostare, doppio clic per togliere. **Metti le fette sui pad**: ogni fetta diventa un WAV e va su una traccia, dalla traccia scelta in giù (fetta 1 = pad 1), con il choke se vuoi una fetta alla volta |

Rotella = zoom, Shift+rotella = scorri, Spazio = ascolta. Ogni modifica e ogni fetta è un WAV nuovo in
`Documenti\PASSO-16\samples` (le fette in una cartella `<nome> chop …`): l'originale non si tocca mai.

## Banche e libreria

Tutto sta in `Documenti\PASSO-16`:

| Cartella | Cosa c'è |
| --- | --- |
| `banche\<nome>` | una banca: i WAV + `banca.json` (quale suono su quale traccia, nomi, parametri) |
| `samples` | i campioni caricati e ricampionati dal pannello |
| qualsiasi altra | finisce nella libreria (per esempio `libreria\PASSO-16 Pack 1`) |

Nel pannello:

- **Banca** (menu): cambia i 16 suoni insieme, con i nomi e i parametri del kit. *Interna* = i
  suoni generati.
- **Salva come…**: salva i 16 suoni attuali, con nomi e parametri, come banca nuova.
- **Importa…**: scegli dei file audio (anche tutti quelli di una cartella): diventano una banca e
  vanno sulle tracce giuste in base al nome (kick, snare, clap, hat chiuso/aperto, tom, rim,
  campana, shaker, piatto, fx, basso, accordi, perc, riser). Oltre 16 restano in libreria.
- **Libreria…**: tutti i WAV di `Documenti\PASSO-16`, con ricerca. Clic su un suono = va sulla
  traccia selezionata e lo senti.

Una cartella copiata a mano in `banche` senza `banca.json` funziona lo stesso: il file lo crea
PASSO-16 la prima volta che la carichi.

## Build

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target PASSO-16 validator render hub_test
```

Lo fa GitHub Actions a ogni push (`.github/workflows/build.yml`): compila, passa il validator di
Steinberg, renderizza 4 battute di prova (`render.wav` tra gli artifact) e prova l'hub.

| Cartella | Cosa c'è |
| --- | --- |
| `core/` | motore audio (`engine`), dati (`model`), suoni interni, WAV, hub HTTP + API della pagina |
| `plugin/` | il plugin VST3 (strumento, MIDI, stato) |
| `resources/passo16.html` | la pagina, compilata dentro il plugin |
| `tests/` | render offline, test dell'hub |
