# What a creature hears: the numbers behind gameplay hearing (S55)

Roadmap S55, first stage (2026-12-21). [perception](../subsystems/perception.md) resolves which listeners heard a sound and how loud, as one figure a listener over the navigation region graph. This page holds what that model's laws and constants rest on: the spreading law, the air's absorption, the threshold of hearing, and what an opening between two spaces takes. It is a reading and a small amount of arithmetic; the measurements of the code are on the subsystem page.

## How each source was read

The marks are [world-sound](world-sound.md#how-each-source-was-read)'s: **[F]** the text was opened and read, **[A]** only its abstract, **[S]** only a search engine's excerpt of it (the sentence is the source's, its context was not seen), **[N]** not read.

**Nothing on this page is [F] or [A] by this row.** The session this row ran in could search the web but could not open a page: its fetch tool reached none of the hosts tried (the two encyclopedia hosts were refused by the session's network allowlist, and no further host was tried after that). So every source new to this page is **[S]**, read as the excerpts a search returned, and the standards' own tables are **[N]**. One figure, the air's, comes from a page of this repository whose row read its source more fully, and is marked with that row's mark and its page. **A later row that can open the sources reads each [S] below before a constant moves on its account**, as [the experiments index](README.md) asks.

What follows from that for the code: only two numbers on this page are defaults in `domain/perception`, both are tunables, and the weaker of the two (the opening's loss) is stated as a choice with its anchor. Thresholds and source levels are the caller's data and are not in the module at all.

**Taken out on 2026-12-23.** This page cited three pages whose text is under a share-alike licence (two encyclopedia articles and an open textbook's page), and such text is not a source here. What rested on them has left the prose and the tables: the fall of a line source's level with distance, the reference pressure a sound pressure level is stated against, and the level of the quietest tone a young person hears at 1 kHz. Each is named where it stood as waiting for a source. A primary source was tried for them that day (the United States' occupational safety agency's technical manual chapter on noise, its public health agency's noise page and its highway administration's noise guidance) and the network refused all three hosts, so nothing was read and nothing is cited in their place. The point source's law stays as the engine's own rule, below, with no citation.

**Licences.** No code and no table was copied from any source: every number below is a fact stated in a sentence of an excerpt, or arithmetic done here. The spreading table's logarithm is `engine::det::log`, the fdlibm port already in the tree under its own notice.

## Spreading and the air

| Statement | Source | Mark |
|---|---|---|
| The air's pure-tone absorption, ISO 9613-1's equations; at 20 °C and 70 % relative humidity **0.00497781 dB a metre at 1 kHz**, 1.0 dB over 200 m | ISO 9613-1:1993's equations as [world-sound](world-sound.md#read-again-by-s114) took them from a page that reproduces them, checked there against the standard's table to 1 %; the constant is `world_sound`'s `k_default_air_db_per_m_1k` | [F] (S114); the standard itself [N] |

**What the code takes.** The spreading law is the engine's own rule and rests on no source: a point source in the open is modelled as spreading its power over a sphere, so the intensity falls as the inverse square of the distance, and that is 20 log₁₀(r₂ / r₁) in level, 6.02 dB at a doubling (computed here: 20 log₁₀ 2 = 6.0206). The rate at which a line source's level falls with distance is waiting for a source; the model has no line source and uses none. `Hearing::spreading_cdb` is that law from one metre, where the event's loudness is stated, and nothing inside the first metre. The air's default is the figure above in the module's units, **498 hundredths of a decibel a kilometre**.

**One figure for every frequency is a choice.** The air's coefficient rises steeply with frequency (computed here on 2026-12-23 from the equations [world-sound](world-sound.md#read-again-by-s114) holds for S114, at 20 °C and 70 %: 15.5 dB at 8 kHz against 1.0 at 1 kHz over the same 200 m), so a single figure at 1 kHz makes a hiss carry too far and a rumble not far enough. 1 kHz was taken because it is where a level is conventionally stated and it is the constant the audible path already pins. At gameplay ranges the air is the small term either way: at 200 m spreading has taken 46 dB and the air 1.

**Left out, as the audible path leaves them out or handles them by band**: the ground's interference, foliage, refraction by wind and temperature, and reverberation indoors. Indoors the level far from a source does not keep falling at 6 dB a doubling: past the room's critical distance the reverberant field holds it up. No figure for that was read and none is used; a sound inside a room is modelled as if in the open, which hears it quieter at the far wall than a real room would.

## The threshold of hearing

| Statement | Source | Mark |
|---|---|---|
| The reference thresholds are for pure tones heard with both ears in a free field, the source in front, the level measured with the listener absent at the place of the head's centre (ISO 389-7); the threshold is the modal value for otologically normal listeners of 18 to 30 (ISO 226); ISO 226:2023's values differ from the previous edition's by up to 0.6 dB | ISO 389-7:2019 and ISO 226:2023, their catalogue pages and previews | [S] for the scope; **the tables themselves [N]** |
| A species' hearing range is by convention the frequencies audible at **60 dB SPL**; for humans by that definition 31 Hz to 17.6 kHz | the University of Toledo comparative hearing laboratory's pages (the Heffners' audiograms and review) | [S] |
| The domestic cat: sounds of 70 dB SPL are heard from **48 Hz to 85 kHz**, "one of the broadest hearing ranges among mammals" | Heffner and Heffner 1985, "Hearing range of the domestic cat" (PubMed 4066516) | [S] of the abstract |
| The red fox: at 60 dB SPL pure tones from **51 Hz to 48 kHz**, most sensitive near **4 kHz** | "A behavioral audiogram of the red fox (*Vulpes vulpes*)" (PubMed 25529529) | [S] of the abstract |
| Three dogs heard a tone at 46 kHz at 64 to 73 dB; dog studies agree on the range of best sensitivity but not on its frequency | a summary of Heffner 1983's dog audiogram, and a 2024 paper's remark | [S] |

**Waiting for a source**: the reference pressure a sound pressure level is stated against, and the level of the quietest tone a young person with sound hearing detects at 1 kHz.

**Not taken**: a lowest threshold for the cat or the dog. The search's reading of the Toledo page's cat table gave about −3 dB at 8 kHz for the Heffners' two cats and about −17 dB for an older study's, from a table the search could not render cleanly; two readings 14 dB apart of a garbled table are not a number, and none is used.

**What the code takes: nothing.** A listener's threshold is the caller's data (`Listener::threshold_cdb`), and the module's default is no threshold at all. What the reading gives a game is where to start:

- **An audiogram's floor is not a game's threshold.** The floor is the quietest tone heard at the frequency the listener hears best, in silence; what level a person's floor stands at is waiting for a source (above), and none was taken for a cat or a dog. A threshold in a game is almost never that: a listener hears a sound over what else is sounding where it stands, so a guard's threshold is the ambient level there plus whatever it takes to notice, not the audiogram's floor. No source for ambient levels by place was read; the one figure seen is "leaves fluttering, 20 dB" in the table below. **A game sets thresholds by its own ambience and its own design, and this page does not give it a number for either.**
- **Species differ in range more than in floor.** What was read separates a cat from a person by the top of its range (85 kHz against 17.6), not by a sourced difference in the quietest sound heard. A one-figure model cannot carry a range; a creature that should hear what a person cannot is a later stage's (a band a sound and a listener), not a lower threshold.

## Thresholds and levels a game starts from

Source levels are the caller's too (`SoundSource::loudness_cdb`, the level one metre from the source). What was seen, every row a search excerpt of a general table, **none stating a measurement's distance and weighting well enough to pin anything**:

| Sound | Level | Source | Mark |
|---|---|---|---|
| Leaves fluttering | 20 dB | the European Commission's health committees' layman's table of sound levels | [S] |
| Normal conversation, for a participant | 60 dB | the same table | [S] |
| A gunshot at close range | about 140 dB | a table of sound pressure levels on an audio engineer's reference site | [S] |
| A firearm | about 150 dB | a university's open textbook on sensation and perception | [S] |

The search's own caution stands: a level without a distance means little, and A-weighted and unweighted levels are not the same measure. The cases in the tree use 50 to 140 dB as round numbers and claim nothing by them.

**What the law gives from such numbers** (computed here with the defaults, open ground, no openings): a 60 dB conversation is 40 dB at 10 m, 20 dB at about 95 m and 0 dB at about 680 m; a 140 dB shot is still 60 dB at about 2.4 km, which is past where a flat, still, quiet world is a fair model, and is why an event carries a budget.

## The loss through an opening

What the model needs is one figure: how much quieter a sound is for having passed through a door or a breach into another space.

| Statement | Source | Mark |
|---|---|---|
| Between two rooms the level difference is the partition's transmission loss less ten times the logarithm of the partition's area over the receiving room's absorption: NR = TL − 10 log₁₀(S / A) | ASTM E90's definition as excerpted; the Federal Highway Administration's noise insulation handbook's facade form, NR = EWNR − 10 log S/A − 6 dB, with S the wall area the noise passes through and A the room's total absorption | [S] |
| Outdoors to indoors through a window, measured in the field: median level differences of **10 dB(A) open**, 16 tilted, 28 closed | a field study of outdoor and indoor levels (PubMed Central PMC5800248) | [S] |
| The European Environment Agency's guidance, as that study gives it: **5 to 10 dB(A)** for open windows, 10 to 15 for slightly open ones | through the same study | [S] |
| The World Health Organization's community noise guidelines (1999): 15 dB from the facade level for a partially open window; a UK planning assumption of 13 dB(A) for an open window | through an Institute of Acoustics conference paper on open and closed windows | [S], second hand |
| A sliding sash in a laboratory: sound reduction indices of 14 and 9 dB at openings of 25 and 200 mm | an Institute of Acoustics paper on open windows | [S] |
| A door opened past 45° insulates negligibly (a numerical study, not a measurement) | a 2025 journal article on partially open doors | [S] |

**No measured figure for an open door between two rooms was found.** What the form above says for one (computed here): an open doorway is a hole, with a transmission loss of 0 dB over its own area, so the level difference between the rooms is 10 log₁₀(A / S) for an opening of area S into a room of absorption A. A doorway of 2 m² into a room of 20 m² of absorption gives 10 dB; into a bare, hard room of 5 m², 4 dB; into a large soft hall of 100 m², 17 dB. So the loss is a property of the room entered at least as much as of the door, and a constant is a stand-in for a room the model does not have.

**The choice: 10 dB an opening** (`perception.hearing.opening_loss_cdb`, 1000). It is the field study's median for an open window, the top of the agency's range for one, under the two planning figures for a partly open one, and what the two-room form gives for an ordinary doorway into a furnished room of ordinary size. It is a tunable, and a game whose rooms are bare stone would lower it by the same form.

**Where the model applies it, and where it cannot.** Only at an edge the region graph shows to be an off-mesh link: two regions of one tile, or of tiles that share no border ([perception](../subsystems/perception.md#the-model)). A gap in a wall that the navigation mesh simply walks through is not charged, and neither is the diffraction round a wall's end: the way round costs its extra length and nothing else. For a wall's end that is too little by what a barrier takes (world-sound's reading of the ISO 9613-2 form: about 5 dB at the line of sight and up to 20 over one edge, by the detour in wavelengths, [F] for S110 through an engineering help page); it was left out because the detour here is measured centroid to centroid, an error of tens of metres, and a barrier term fed a detour that coarse would be noise. Portal points from the graph would make it possible.

## What would replace what

| Number | Standing | What would replace it |
|---|---|---|
| 6.02 dB a doubling | arithmetic | nothing |
| 498 hundredths of a dB a kilometre | [F] by S114, through its page | a band a sound, when a stage wants a creature that hears what a person cannot |
| 1000 hundredths of a dB an opening | a choice on [S] figures for windows and a two-room form computed here | a measured open-door level difference between rooms, or the room's absorption once rooms carry one |
| Thresholds and source levels | not in the code | a game's own, from sources that state distance and weighting |

**Not read, and named so a later row reads them first**: a primary source for the reference pressure of a sound pressure level, for a young person's threshold at 1 kHz and for a line source's spreading (an acoustics standard or textbook, or a government page that states them); ISO 389-7's and ISO 226's tables; the Heffners' audiogram tables for the dog and the cat; the WHO guidelines' own text; any measurement of the level difference across an open interior door; any table of ambient levels by place with its weighting.
