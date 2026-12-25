# Crouching: where the numbers come from (2026-11-17, roadmap P54)

The walker's crouch ([apps](../subsystems/apps.md#crouching)) and the body's crouch layer ([apps](../subsystems/apps.md#the-crouch-layer)) stand for a person walking bent under a low roof. This page is what the numbers they pin rest on, how far each source was read, and which numbers are choices.

**How far the sources were read.** On 2026-11-17 none of the papers below was read whole: each was read through its abstract and the secondary descriptions a search returned. **On 2026-12-24 one was read whole** (Gallagher, Pollard and Porter 2010), a second in part (Gallagher and colleagues 2011), and two as abstracts on institutions' own pages (Hodgskiss & Zschernack; Grasso et al.), another host of each refusing the fetch. Friedrich et al. could not be opened. The table says which is which; a number from an abstract, a review or a search summary is to be checked against the full text before anyone leans on it harder than a default.

## The sources

| Source | What it measured | Read as | What it gave |
|---|---|---|---|
| Hodgskiss & Zschernack 2013, *Ergonomics SA* (ajol.info, "Main Article Content" 124239) | treadmill walking at 3.5 km/h under vertical restrictions of 85% and 70% of each subject's stature; muscle activity and perceived exertion | the abstract, 2026-12-24, on the South African CSIR's repository page (© 2013 SA ePublications; the university's copy refused, 403): 12 women and 12 men of 18 to 25, four minutes a condition, seven muscles | the restriction (70% of stature) and the speed held under it (3.5 km/h, 0.97 m/s); the most local exertion at the lowest restriction, the neck, lower back and hamstrings |
| Gallagher, Pollard & Porter 2010, *Proceedings of the Human Factors and Ergonomics Society 54th Annual Meeting*, 1149–1153 (stacks.cdc.gov 227270, not subject to United States copyright); Gallagher et al. 2011, *Gait & Posture* (227276, Elsevier's): NIOSH mining research | nine subjects (168.0 ± 7.6 cm) stoop-walking under a 1.22 m ceiling and crawling at their own pace, set beside Winter's 1991 upright walk | the 2010 paper whole, the 2011 one in part, 2026-12-24 | upright walking is not an option below about 1.2 m of seam height: workers stoop-walk or crawl, at a lower top speed and a higher metabolic cost. **Stoop-walking under 1.22 m, about 73% of their stature: 1.01 m/s** (2011: ± 0.32), a stride of 1.04 m at 113 steps/min, against Winter's 1.33 m/s and 1.51 m upright; the knee about 25° more flexed than in walking, never under about 25° and up to almost 90°; crawling 0.50 m/s on hands and knees, 0.32 on the knees |
| Friedrich et al. 2000, *Spine* | spinal angles of 22 sewage workers walking at five headrooms down to 1.05 m | search summary; **could not be opened** (its publisher's page answered 402 on 2026-12-24) | lumbar flexion (the trunk's forward lean) and cervical and thoracic extension (the head kept up) grow as the headroom drops |
| Grasso, Zago & Lacquaniti 2000, *J. Neurophysiol.* 83(1): 288–300 | five healthy adults walking erect, knee-flexed, and knee- and trunk-flexed, at several speeds; kinematics, ground reaction forces, EMG | the abstract, 2026-12-24, on the authors' university's record (all rights reserved; the publisher refused, 403) | bent walking's mechanical efficiency falls below erect walking's past 1 m/s; the limb segments keep their planar covariation bent (the gait's shape survives the crouch) |
| Davis et al., *Safety Science* (2018; doi 10.1016/j.ssci.2017.12.032), "Characterizing posture and associated physiological demand during evacuation" | posture and demand of stooped and crouched movement in restricted heights | title and journal only (the PDF did not render) | not used for a number; the next source to read |
| Evacuation reviews (Li et al., *Physica A* 2022; a 2023 PMC review) | stoop-walking and crawling speeds against upright | search summaries | stoop-walking slows people much less than crawling (crawling 0.5–0.87 m/s); stoop-walking flow 26% under normal walking |

## The numbers chosen

| Number | Value | From |
|---|---|---|
| `view.walk.crouch_height` | 1.25 m | 70% of the 1.8 m standing capsule, the lower restriction Hodgskiss & Zschernack walked subjects under, and about the 1.22 m ceiling Gallagher's subjects stoop-walked under |
| `view.walk.crouch_eye_height` | 1.1 m | the standing eye's 0.15 m under the crown, kept: the crouch bends the body and the head stays the head (Friedrich: the neck extends to keep the head up as the trunk flexes) |
| `view.walk.crouch_speed` | 1.0 m/s | 1.01 m/s, the pace Gallagher's subjects chose under 1.22 m; 3.5 km/h (0.97 m/s) held under the 70% restriction; Grasso et al.'s efficiency falling past 1 m/s says faster costs more than it is worth; well above crawling's 0.5–0.87 m/s, as the reviews say stoop-walking is |
| `view.walk.crouch_time_s` | 0.25 s | **no source**: the eye's travel between the heights is a knob of feel; a stand-to-crouch transition time was not found |
| `view.player.crouch_trunk_deg` | 30° | **a choice inside Friedrich's trend**, not a measured value: the trunk leans more as the room drops, and 30° at 70% of stature leaves the legs a knee flexion of 111° on the test body, its hips at 0.95 m and its eye at 1.65 m (the hips drop 0.43 m) |

## What the layer simplifies

- **The legs are two bones in the sagittal plane** (the knee forward, the sole level); the hip's abduction, a knee's valgus and the ankle's own dorsiflexion limit are not modelled. On the test body a full crouch bends the knee 111°, deep for a walk (Gallagher's stoop-walkers flexed it to almost 90°); a rig whose eye sits lower or whose trunk leans further bends it less.
- **The head is not counter-extended**: Friedrich's workers extended the neck as the trunk flexed; here the look layer (P58) decides where the head points, from the camera's pitch.
- **The gait is not changed**: the walk clip plays on the bent legs at its own stride. A crouched gait (shorter steps, a longer stance) is the next layer, roadmap P56's stride matching.
