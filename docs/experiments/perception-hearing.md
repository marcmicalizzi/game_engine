# What a creature hears: the numbers behind gameplay hearing (S55)

Roadmap S55, first stage (2026-12-21). [perception](../subsystems/perception.md) resolves which listeners heard a sound and how loud, as one figure a listener over the navigation region graph. This page holds what that model's laws and constants rest on: the spreading law, the air's absorption, the threshold of hearing, and what an opening between two spaces takes. It is a reading and a small amount of arithmetic; the measurements of the code are on the subsystem page.

## How each source was read

The marks are [world-sound](world-sound.md#how-each-source-was-read)'s: **[F]** the text was opened and read, **[A]** only its abstract, **[S]** only a search engine's excerpt of it (the sentence is the source's, its context was not seen), **[N]** not read.

**Nothing in the tables below is [F] or [A] by this row**; ["Read again"](#read-again), near the end, holds a second reading, made through a tool that answers questions about a page, under a mark of its own. This row could search the web but could not open a page: its fetch tool reached none of the hosts tried (the two encyclopedia hosts were refused by a network allowlist, and no further host was tried after that). So every source new to these tables is **[S]**, read as the excerpts a search returned, and the standards' own tables are **[N]**. Two findings, the fall of a level with distance and the air's absorption, come from a page of this repository whose rows read their sources more fully, and are marked with those rows' marks and their page. **A search excerpt is a pointer and not a read** (the rule since 2026-12-23): a figure marked [S] is known from an excerpt only, its citation below names the excerpt and not the page behind it, which nobody opened, and nothing is pinned by it. **A later row that can open the sources reads each [S] below before a constant moves on its account**, as [the experiments index](README.md) asks. **Terms**: each source's are given beside it as this page or this repository records them; "terms not read" says that no licence or terms of use was read for it by this row and none is on record here.

What follows from that for the code: only two numbers on this page are defaults in `domain/perception`, both are tunables, and the weaker of the two (the opening's loss) is stated as a choice and is known from search excerpts only, waiting for a source that someone opens ([below](#the-loss-through-an-opening)). Thresholds and source levels are the caller's data and are not in the module at all.

**A source's terms do not take a finding out.** A finding is used whatever the terms of the page that states it: said in this page's own words, cited, its source's terms given as they are on record, and nothing copied. What decides whether a figure may pin anything is how its source was read. On 2026-12-23 this page took out what it had from two pages under a share-alike licence, for that licence alone; on 2026-12-26 that was settled by the rule above:

- **An open textbook's page**, for the fall of a level with distance from a point and from a line: back in the table below, through [world-sound](world-sound.md#propagation-outdoors)'s reading of it for S110. This row did not open it.
- **An encyclopedia article**, for the reference pressure of a sound pressure level and a young person's threshold at 1 kHz: seen in a search excerpt only and never opened, so its two facts are said below as `SOURCE-OWED`, for that reason and not for its licence ([the threshold of hearing](#the-threshold-of-hearing)). The article's own clause, which this page once quoted, stays out.
- The 8 kHz absorption figure had been read off world-sound's table, which is that textbook page's. It is computed (below), and stays so.

A primary source was tried for these on 2026-12-23 (the United States' occupational safety agency's technical manual chapter on noise, its public health agency's noise page and its highway administration's noise guidance) and the network refused all three hosts, so none of the three was read and none is cited.

**Licences.** No code and no table was copied from any source: every number below is a fact its source states, known in the way its mark says, or arithmetic done here. The spreading table's logarithm is `engine::det::log`, the fdlibm port already in the tree under its own notice.

## Spreading and the air

| Statement | Source | Mark |
|---|---|---|
| Outdoors, each doubling of the distance takes 6 dB off the level of a sound that comes from a point, and 3 dB off one that comes from a line | the *Engineering Acoustics* wikibook's page on outdoor sound propagation, which cites Crocker 1998 and Kinsler 2000 for it, as [world-sound](world-sound.md#propagation-outdoors) holds it from S110 (opened for S110 through a fetch tool, not by this row; the two books not read). Terms: share-alike, by this page's record of 2026-12-23; which licence and version is not on record here | [F] (S110); the books [N] |
| The air's pure-tone absorption, ISO 9613-1's equations; at 20 °C and 70 % relative humidity **0.00497781 dB a metre at 1 kHz**, 1.0 dB over 200 m | ISO 9613-1:1993's equations as [world-sound](world-sound.md#read-again-by-s114) took them for S114 from a page that reproduces them (opened for S114, not by this row; terms not read: that page records none for it). The check there was against the table [world-sound](world-sound.md#propagation-outdoors) holds from S110, which came from the open textbook page of the row above (its terms are there; the page itself flags that table as dubious, and no figure here is taken from it): the equations gave that table to its last digit and a case holds its values to 1 %. So the check is against that page's table and not against the standard's, which nobody read. The constant is `world_sound`'s `k_default_air_db_per_m_1k` | [F] (S114); the standard itself [N] |

**What the code takes.** The point's half of the first row. The code carries it as the law behind the figure and not as a rounded 6: a point source in the open is modelled as spreading its power over a sphere, so the intensity falls as the inverse square of the distance, and that is 20 log₁₀(r₂ / r₁) in level, 6.02 dB at a doubling (computed here: 20 log₁₀ 2 = 6.0206), which is the row's 6 dB. The line's half is used by nothing: the model has no line source. `Hearing::spreading_cdb` is that law from one metre, where the event's loudness is stated, and nothing inside the first metre. The air's default is the figure above in the module's units, **498 hundredths of a decibel a kilometre**.

**One figure for every frequency is a choice.** The air's coefficient rises steeply with frequency (computed here on 2026-12-23 from the equations [world-sound](world-sound.md#read-again-by-s114) holds for S114, at 20 °C and 70 %: 15.5 dB at 8 kHz against 1.0 at 1 kHz over the same 200 m), so a single figure at 1 kHz makes a hiss carry too far and a rumble not far enough. 1 kHz was taken because it is where a level is conventionally stated and it is the constant the audible path already pins. At gameplay ranges the air is the small term either way: at 200 m spreading has taken 46 dB and the air 1.

**Left out, as the audible path leaves them out or handles them by band**: the ground's interference, foliage, refraction by wind and temperature, and reverberation indoors. Indoors the level far from a source does not keep falling at 6 dB a doubling: past the room's critical distance the reverberant field holds it up. No figure for that was read and none is used; a sound inside a room is modelled as if in the open, which hears it quieter at the far wall than a real room would.

## The threshold of hearing

| Statement | Source | Mark |
|---|---|---|
| The reference thresholds are for pure tones heard with both ears in a free field, the source in front, the level measured with the listener absent at the place of the head's centre (ISO 389-7); the threshold is the modal value for otologically normal listeners of 18 to 30 (ISO 226); ISO 226:2023's values differ from the previous edition's by up to 0.6 dB | search excerpts of the catalogue pages and previews of ISO 389-7:2019 and ISO 226:2023; not opened; terms not read | [S] for the scope; **the tables themselves [N]** |
| A species' hearing range is by convention the frequencies audible at **60 dB SPL**; for humans by that definition 31 Hz to 17.6 kHz | a search excerpt of the University of Toledo comparative hearing laboratory's pages (the Heffners' audiograms and review); not opened; terms not read | [S] |
| The domestic cat: sounds of 70 dB SPL are heard from **48 Hz to 85 kHz**, which the abstract counts among the widest ranges of any mammal | a search excerpt of the abstract of Heffner and Heffner 1985, "Hearing range of the domestic cat" (PubMed 4066516); neither the record nor the paper opened; terms not read | [S] of the abstract |
| The red fox: at 60 dB SPL pure tones from **51 Hz to 48 kHz**, most sensitive near **4 kHz** | a search excerpt of the abstract of "A behavioral audiogram of the red fox (*Vulpes vulpes*)" (PubMed 25529529); neither the record nor the paper opened; terms not read | [S] of the abstract |
| Three dogs heard a tone at 46 kHz at 64 to 73 dB; dog studies agree on the range of best sensitivity but not on its frequency | search excerpts of a summary of Heffner 1983's dog audiogram and of a 2024 paper's remark; neither opened; terms not read | [S] |

**SOURCE-OWED: where 0 dB SPL stands.** Sound pressure levels in air are counted from an RMS pressure of 20 µPa, and a 1 kHz tone at that pressure is about as faint as a young listener with healthy ears can make out. A game that sets a threshold against silence would rest on both facts. Both are known here only from a search excerpt of an encyclopedia's article on the threshold of hearing (share-alike by this page's record of 2026-12-23; not opened) **[S]**, so they wait for a source that someone opens, and **they pin nothing**: no constant, default or test of `domain/perception` holds either. (The audible path's zero is an intensity its comment puts within 0.1 dB of 20 µPa, `k_intensity_ref` in `systems/world_sound/src/water_field.cpp`; that is not this row's, and it is no reading of a source for it.)

**Not taken**: a lowest threshold for the cat or the dog. The search's reading of the Toledo page's cat table gave about −3 dB at 8 kHz for the Heffners' two cats and about −17 dB for an older study's, from a table the search could not render cleanly; two readings 14 dB apart of a garbled table are not a number, and none is used. ("Read again" has one of each, second hand.)

**What the code takes: nothing.** A listener's threshold is the caller's data (`Listener::threshold_cdb`), and its default of 0 is a level of 0 dB and not the absence of a threshold. What the reading gives a game is where to start:

- **An audiogram's floor is not a game's threshold.** The floor is the quietest tone heard at the frequency the listener hears best, in silence; what level a person's floor stands at is source-owed (above), and none was taken for a cat or a dog ("Read again" has what a second reading gave, none of it at 1 kHz). A threshold in a game is almost never that: a listener hears a sound over what else is sounding where it stands, so a guard's threshold is the ambient level there plus whatever it takes to notice, not the audiogram's floor. No source for ambient levels by place was read for this table; the one figure seen is "leaves fluttering, 20 dB" in the table below, and "Read again" has a few more, none for a forest, a farm or a village. **A game sets thresholds by its own ambience and its own design, and this page does not give it a number for either.**
- **Species differ in range more than in floor.** What the excerpts give separates a cat from a person by the top of its range (85 kHz against 17.6), not by a sourced difference in the quietest sound heard. A one-figure model cannot carry a range; a creature that should hear what a person cannot is a later stage's (a band a sound and a listener), not a lower threshold.

## Thresholds and levels a game starts from

Source levels are the caller's too (`SoundSource::loudness_cdb`, the level one metre from the source). What was seen, every row a search excerpt of a general table that was not opened, **none stating a measurement's distance and weighting well enough to pin anything, and nothing is pinned by any of them**:

| Sound | Level | Source | Mark |
|---|---|---|---|
| Leaves fluttering | 20 dB | a search excerpt of the European Commission's health committees' layman's table of sound levels; not opened; terms not read | [S] |
| Normal conversation, for a participant | 60 dB | the same excerpt | [S] |
| A gunshot at close range | about 140 dB | a search excerpt of a table of sound pressure levels on an audio engineer's reference site; not opened; terms not read | [S] |

A fourth row, a firearm's level from a search excerpt of a university's open textbook on sensation and perception, was taken out on 2026-12-23 and is left out: the textbook was not opened, so the figure would pin nothing, and nothing here needs it. The search's own caution stands: a level without a distance means little, and A-weighted and unweighted levels are not the same measure. The cases in the tree use 50 to 140 dB as round numbers and claim nothing by them.

**What the law gives from such numbers** (computed here with the defaults, open ground, no openings): a 60 dB conversation is 40 dB at 10 m, 20 dB at about 95 m and 0 dB at about 680 m; a 140 dB shot is still 60 dB at about 2.4 km, which is past where a flat, still, quiet world is a fair model, and is why an event carries a budget.

## The loss through an opening

What the model needs is one figure: how much quieter a sound is for having passed through a door or a breach into another space.

| Statement | Source | Mark |
|---|---|---|
| Between two rooms the level difference is the partition's transmission loss less ten times the logarithm of the partition's area over the receiving room's absorption: NR = TL − 10 log₁₀(S / A) | a search excerpt of ASTM E90's definition; a search excerpt of the Federal Highway Administration's noise insulation handbook's facade form, NR = EWNR − 10 log S/A − 6 dB, with S the wall area the noise passes through and A the room's total absorption; neither opened; terms not read | [S] |
| Outdoors to indoors through a window, measured in the field: median level differences of **10 dB(A) open**, 16 tilted, 28 closed | a search excerpt of a field study of outdoor and indoor levels (PubMed Central PMC5800248); not opened; terms not read | [S] |
| The European Environment Agency's guidance, as that study gives it: **5 to 10 dB(A)** for open windows, 10 to 15 for slightly open ones | the same search excerpt of that study; the agency's guidance itself not read; terms not read | [S] |
| The World Health Organization's community noise guidelines (1999): 15 dB from the facade level for a partially open window; a UK planning assumption of 13 dB(A) for an open window | a search excerpt of an Institute of Acoustics conference paper on open and closed windows, which gives both; neither the paper nor the guidelines opened; terms not read | [S], second hand |
| A sliding sash in a laboratory: sound reduction indices of 14 and 9 dB at openings of 25 and 200 mm | a search excerpt of an Institute of Acoustics paper on open windows; not opened; terms not read | [S] |
| A door opened past 45° insulates negligibly (a numerical study, not a measurement) | a search excerpt of a 2025 journal article on partially open doors; not opened; terms not read | [S] |

**No measured figure for an open door between two rooms was found.** What the form above says for one (computed here): an open doorway is a hole, with a transmission loss of 0 dB over its own area, so the level difference between the rooms is 10 log₁₀(A / S) for an opening of area S into a room of absorption A. A doorway of 2 m² into a room of 20 m² of absorption gives 10 dB; into a bare, hard room of 5 m², 4 dB; into a large soft hall of 100 m², 17 dB. So the loss is a property of the room entered at least as much as of the door, and a constant is a stand-in for a room the model does not have.

**The choice: 10 dB an opening** (`perception.hearing.opening_loss_cdb`, 1000). **It is known from search excerpts only and waits for a source that someone opens**: no page behind a figure in the table above was opened, so none of them pins it, and it stands as a choice until one is read. By the excerpts it is the field study's median for an open window, the top of the agency's range for one, under the two planning figures for a partly open one, and what the two-room form, itself from an excerpt, gives for an ordinary doorway into a furnished room of ordinary size. It is a tunable, and a game whose rooms are bare stone would lower it by the same form.

**Where the model applies it, and where it cannot.** Only at an edge the region graph shows to be an off-mesh link: two regions of one tile, or of tiles that share no border ([perception](../subsystems/perception.md#the-model)). A gap in a wall that the navigation mesh simply walks through is not charged, and neither is the diffraction round a wall's end: between two regions the way round costs its extra length and nothing else, and inside one region a wall costs nothing at all, since the straight distance is taken there. For a wall's end that is too little by what a barrier takes (world-sound's reading of the ISO 9613-2 form: about 5 dB at the line of sight and up to 20 over one edge, by the detour in wavelengths, [F] for S110 through an engineering help page, opened for S110 and not by this row; terms not read); it was left out because the detour here is measured centroid to centroid, an error of tens of metres, and a barrier term fed a detour that coarse would be noise. Portal points from the graph would make it possible.

## Read again

A second reading for this row (2026-12-21) reached pages the first could not. It went through a fetch tool that converts a page and answers questions about it, so each figure is that tool's answer, taken once, and not text read by eye. That is less than [F] or [A] says, so the rows carry a mark of their own: **[T]**, the page was opened by such a tool; **[T] abstract**, only the abstract was. No source's terms were recorded in that reading. **A tool's answer pins nothing**: the table is kept because it names pages that were opened and what to look for in them, and no constant, default or test bound in `domain/perception` rests on a figure of it (checked against the code on 2026-12-26). A row that wants one of these figures reads its source first.

| Statement | Source | Mark |
|---|---|---|
| People hear 31 Hz to 17.6 kHz at 60 dB SPL, best at **−10 dB SPL** at 2 and 4 kHz | Jackson, Heffner and Heffner 1999, *J. Acoust. Soc. Am.* 106, 3017-3023, doi 10.1121/1.428121 | [T] abstract |
| Lowest thresholds: cat **−3 dB** at 8 to 16 kHz, sheep −6 dB at 10 kHz, pig 9 dB at 8 kHz; dog 0 dB at 2 to 8 kHz, by electrophysiology and not by behaviour | Lue and others 2023, "Sheep as a large animal model for hearing research", *Lab. Anim. Res.*, PMC10680324, Table 2, which cites the originals; those not opened | [T], second hand |
| White-tailed deer: 115 Hz to 54 kHz at 60 dB SPL, best −3 dB at 8 kHz | H. Heffner and H. E. Heffner 2010, *J. Acoust. Soc. Am.* 127, EL111-114, doi 10.1121/1.3284546 | [T] abstract |
| Speech: casual 50 dBA, normal 58, loud 76 for men and 72 for women and children, shouted 89 and 82; **the microphone's distance is not stated** | Pearsons, Bennett and Fidell 1977 (United States Environmental Protection Agency), as two posts by J. Galster on an audiology blog give it; the report not opened | [T] of the posts, second hand |
| Outdoor background, illustrative and with no metric or duration given: 10 dBA in a bare volcanic crater, about 20 on a remote trail or among rustling leaves, 40 for crickets at 5 m | United States National Park Service, "Understanding Sound" | [T] |
| Outdoors by a wind farm with its turbines off: 35 to 40 dBA in a wind of 3 m/s, 40 to 48 at 6 m/s | Berger and others 2015, *Frontiers in Public Health* 3, PMC4338604, Table 6 | [T] |
| A tone is detected when it stands **20 dB** over the noise's level per hertz for a person and 26 dB for a typical bird | *Acoustics Today* 15(3), 2019, p. 22 | [T] |
| Closing a bedroom door took a smoke alarm from 95 to 78 dBA inside, **17 dB more** than the open door, for one house and one door | UL Fire Safety Research Institute, "Close Before You Doze", part III | [T] |

What a game can take from it, as a place to start and not as a pin: a guard's threshold is nearer 20 to 45 dB than 0, by the background where the guard stands; and a shut door is a larger loss than an open one, which a game that shuts doors says by removing the link (silence) today, since the model has one figure an opening. Still not found by either reading: a measured level difference through an open interior door, a footstep, a door closing or hooves at a stated distance, and a background for a forest, a farm or a village.

## What would replace what

| Number | Standing | What would replace it |
|---|---|---|
| 6.02 dB a doubling | arithmetic from the inverse square; 6 dB is [F] by S110, through its page | nothing |
| 498 hundredths of a dB a kilometre | [F] by S114, through its page; checked there against the open textbook page's table, not the standard's | a band a sound, when a stage wants a creature that hears what a person cannot |
| 1000 hundredths of a dB an opening | a choice, known from search excerpts only ([S] figures for windows and a two-room form computed here from an excerpted definition); waiting for a source that someone opens | a measured open-door level difference between rooms, or the room's absorption once rooms carry one |
| Thresholds and source levels | not in the code | a game's own, from sources that state distance and weighting |

**Not read, and named so a later row reads them first**: a primary source for the reference pressure of a sound pressure level and for a young person's threshold at 1 kHz (an acoustics standard or textbook, or a government page that states them); Crocker 1998 and Kinsler 2000, which the spreading row's page cites; ISO 389-7's and ISO 226's tables; the Heffners' own audiogram papers for the dog and the cat; the WHO guidelines' own text; any measurement of the level difference across an open interior door; any table of ambient levels by place with its weighting.
