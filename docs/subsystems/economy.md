# economy (domain, capability)

**Purpose.** The consumer of world events that [05 §5.7](../plan/05-simulation.md#57-world-events-and-consequences) asks for: values that events push, that saturate, and that settle back to a baseline; stocks that are conserved; prices that follow a stock; standings between two parties. **The mechanism only** ([05 §5.1](../plan/05-simulation.md#51-principles)): which goods exist, what a fire does to flour, what a price means to a shopkeeper and who is whose enemy are the game's, which declares them and maps its own events onto pushes by a table of rules. Roadmap S54; the sources are on [the grounding page](../experiments/economy-grounding.md). Built in `msvc-debug` with its cases green (2026-12-23); the other toolchains have not compiled it yet.

It holds aggregates and never people. Its cost goes with how many of its values are away from rest, not with the population or with time.

## Owned data

- **Variables**: a bounded value with a baseline, a low and a high, a half-life, a band and a tile. A price and a standing are variables.
- **Accounts**: a stock of one good at one place, never below zero. What the place is, is the game's.
- **Goods**: a ledger each, made by the first account that names the good: opened, produced, consumed, the stock over all accounts, and what pushes asked for and did not get.
- **Prices**: the account a price follows, the need it is measured against, its curve and its bounds.
- One table of names, sorted by id, over variables, accounts and goods: **one id names one thing**. The list of variables away from rest, sorted by id. The game's rules, sorted by their own ids. Counters.

Everything is an i64: an amount is in **thousandths of a unit**, a time in microseconds. No float is held or computed.

## The decay

A variable away from its target by d comes back as d · 2^(−t / half-life). Why that form, and that no source gives a half-life to default to: [the grounding page](../experiments/economy-grounding.md#a-price-that-is-out-of-line-comes-back).

**A value is a function of when it is asked.** A variable keeps its *anchor*, the value it had at its last push (or at its target's last move) and the time of it; `value` works out what is left in one go, however long ago that was. The step stores nothing for a variable still on its way. So one step of 720 hours and 720 steps of one hour leave the same bytes, exactly, and a skipped month costs one evaluation. Applying the step's factor to its own result each hour would not: it drops a fraction every time, and for a push of a thousand units and a half-life of 168 hours ends up to 245 thousandths low after those 720 steps (each drop, under one, has itself decayed since, and the sum of those is under 1 / (1 − 2^(−1/168)) = 243; the factor's error and the one step's own fraction are the other two). The test holds both.

**The arithmetic** (`decay.h`). Whole half-lives are a shift. The rest of a half-life is read off in binary by long division, and each digit that is one multiplies in an entry of a table of 31: 2^(−1/2), 2^(−1/4), 2^(−1/8) … as whole numbers over 2^31. No C library function is called, so every toolchain computes the same bytes. The factor is within 47 / 2^31 (2.2 · 10^−8) of the true one: each of 31 products drops under one and carries under a half from its table entry. It is held at a half or more, which it is in truth, so a value does not tick up as a half-life comes round. Between two times closer than about a part in ten million of a half-life the value may still step up, by at most about 2 · 10^−8 of the deviation: a thousandth or nothing for a deviation up to some tens of thousands of units, and some twenty thousand units for one of 10^12. Two of the economy's own steps are farther apart than that for any half-life under 1,100 years at the hourly step, and under nineteen at the tunable's shortest, a minute. The product of an amount and the factor would need 93 bits: the amount is split at bit 31 and the answer is still exact.

**Rounding is toward zero**, always. A deviation loses its fraction, so it reaches nothing and the variable comes to rest on its target instead of stalling a thousandth away.

## At rest

A variable at its target costs nothing: it is not on the list the step walks. A push or a moved target puts it there; the step takes it off once it has settled **and** has said what band it is in. A settled variable's anchor is written one way (the target, at time zero), so the state's bytes do not tell which step found it settled.

## Saying so

A variable with a `band` raises `engine.economy.Changed` when it is in another band than the last one it said: whole bands from its baseline, toward zero, so the band around the baseline is twice as wide as the rest. That is judged when a push is heard and at the step, and nowhere else: no event for a step that crossed nothing. A crossing by a direct call (`push` from the host's code, a stock moved) is said at the next step. If the bus refuses the event, by its depth cap or a full bank, the band stays unsaid, the refusal is counted, and the next step says the band the value is in by then, if that is not the one last said.

## Stocks

`transfer`, `produce` and `consume` move whole thousandths, **whole or not at all**: more than is there, another good, an unknown account or an amount past the limit moves nothing and says which. `transfer_share` moves a share in thousandths of what an account holds, rounded down: **the remainder stays with the account that paid**, which is the one place a division meets a stock.

A `Push` at an account is different: it **takes what is there and counts the rest as lost**. An event has no caller to be told no; a fire that would burn more flour than the granary holds burns the granary.

**Conservation**: for each good, the sum over its accounts is what was opened plus what was produced less what was consumed. `conserved()` walks every account and checks it, for a test or a telemetry alert; `totals` gives a good's ledger.

## A price

A price's target is its baseline times a ratio read off a curve at the stock's cover of the need, stock / need, and held between the price's own two bounds. The curve is up to eight points, cover rising and ratio not, with straight lines between them, level outside them. When the stock or the need moves, the target moves at once and the price follows at its half-life: nothing jumps. A push moves a price as it moves any variable, and it settles back.

`davenant_curve()` is one a game may use; there is no default ([the grounding page](../experiments/economy-grounding.md#a-short-stock-and-a-dear-price) says what it is and what about it is this engine's choice).

## A standing

A variable between two parties, found by `standing_id(from, to)`. `EconomyConfig::symmetric_standings` says whether the two directions are one value (the default) or one each. What moves it is a rule of the game's.

## Events and rules

`engine.economy.Push` moves a variable or an account by an amount, for whoever wants no table. A `Rule` is an id, an event type, a target, an amount and optionally a function that says from the payload whether this event counts; `attach(bus, rules)` copies the table and subscribes to its types.

**One event may match many rules, and they answer in the order of their ids**, never in the order the table lists them or was filled in. The order shows: a push held at a bound and one the other way leave different values either way round, and what the pushes say goes out in it. So `attach` sorts its copy once, and refuses a rule with no id and two rules with one. The ids are the game's data, and a table's alone: they need not differ from a variable's id or from another economy's rules. A rule on `Push` comes after the push itself.

**Two economies on one bus** both hear every `Push`; one that names nothing here is counted as an unknown target and ignored, which is how an id tells them apart.

**A rule may hear `Changed`**, and when it does depends on what said it:

- **Said while answering an event** (a push was heard and crossed a band), by an economy with a rule on `Changed`: it raises from its handler a type it hears, and the bus's self-loop guard ([events](events.md#the-runaway-guards)) carries the word to the next tick, for everybody who hears it. An economy with no such rule says it in the same delivery, to the rules of others as to any listener.
- **Said by the step**: the step answers no event. Under `install` it runs on the timing wheel, before the bus delivers `EventsIn`, and raises as a source and not as a subscriber, which is all the guard looks at. So the word is heard **in that same tick**, unless one of the bus's caps holds it over, and a rule that hears it, this economy's own included, pushes in that tick.

**It cannot loop within a tick.** A step says at most one word for each variable it visits. A push that a rule makes on hearing one is made in the handler of an economy that hears `Changed`, so whatever that push says is of the first kind and waits. One hop, then a tick. The same holds with several economies, since each whose rules hear `Changed` carries its own words. A game's subscriber that turns `Changed` into an event of its own is outside this: an economy whose rules hear only that event is not answering its own type, and such a round goes on within the tick until the depth cap.

**Why the step's words are not held over as well.** What has to be kept out of a tick is an economy feeding itself, and one hop does that. Holding the step's words for a tick would make them state, to be saved and compared, and would bring every listener its news a tick late with a value a tick old; and the word and its answer would still share the tick the word is heard in.

**A chain between consequences ends.** Two economies that push each other up go on a tick at a time until the bus's depth cap refuses the next word, which is counted on both sides. The band left unsaid is said at the next step as a new chain, if the value is then in another band than the last one said, so a pair that feeds itself harder than it decays goes on, a cap's worth of steps an hour, until both are at their bounds: bounded, and visible in `depth_dropped`, but not settled. **Rules that answer only a move away from the baseline settle**, because a value on its way back makes none; the test's two values stand above their baselines, so there a rise is such a move.

## LOD policy

None of its own by distance: the economy is an aggregate already and runs the same at every tier. Its clock is one table system at `Input` in every tier, its step a periodic on the timing wheel. **A fast-forward passes it by**: its summarizer moves the clock and does nothing else, since a value needs no catching up. A summarized interval raises no events ([sim](sim.md#the-contract-every-lod2lod3-system-must-meet)), so what crossed a band in it is said once, by the first step after it.

## Determinism

`hashed` ([ADR-0010](../adr/0010-deterministic-sim-and-lod-contract.md)). State is integers; pushes come in the bus's stated order, and one event's rules in the order of their ids; the step walks variables by id; the emitter's key is the step's own time. `append_state` gives everything that decides what the economy does next, in id order, and `state_hash` its hash.

## Invariants

- A variable is never outside its low and high, whatever pushes it.
- A stock is never below zero, and a good's stock over all accounts never past 10^12 units (`k_max_amount`, 10^15 thousandths), so no sum here overflows.
- For every good, opened + produced − consumed = the sum of its accounts.
- What clamping cost is counted on the variable or the good, up to the largest u64, where the count stops.
- Once a step has run at a time, the state does not depend on how many steps came before it.
- No allocation in a push or a step.

## Limits

| What | Limit | Past it |
|---|---|---|
| An amount, a bound, a value, a good's whole stock | 10^12 units | a definition, a push or a production is refused |
| A good produced, or opened, in all | 4 · 10^15 units | the production or the account is refused |
| A curve's cover and ratio, a price's bounds | a thousandfold | the curve or the price is refused; a cover is held there |
| A half-life | 2^61 microseconds | the variable is refused |
| The step | no shorter than the scheduler's tick | the wheel lengthens it |

## Public API

`domain/economy/economy.h`: `Economy` (`define_variable`, `define_standing`, `define_account`, `add_curve`, `define_price`, `standing_id`, `attach`, `install`, `schedule`, `on_timer`, `set_time`, `now`, `step`, `push`, `set_need`, `transfer`, `produce`, `consume`, `transfer_share`, `value`, `target`, `lost`, `stock`, `totals`, `active`, `counters`, `conserved`, `append_state`, `state_hash`), `EconomyConfig` and `config_from_tunables`, the descriptions, `Rule`, `Flow`, `PushResult`, `GoodTotals`, `EconomyCounters`. `domain/economy/decay.h`: `decay`, `half_life_factor`, `k_half_powers`, `PricePoint`, `valid_curve`, `price_ratio`, `coverage_of`, `davenant_curve`, the limits. Schema: `domain/economy/schemas/economy.schema` (`engine.economy.Push`, `Changed`). Tunable: `sim.economy.step_minutes`, 60 game minutes.

A host makes one, defines what is in it, attaches it to its bus with the rules, installs it into its scheduler, and hands `on_timer` what the scheduler's event sink receives:

```cpp
auto deliver = [&](const sim::TimerEvent& event) {
  if (economy.on_timer(event)) return;
  // the host's other periodics
};
scheduler.set_event_sink(sim::make_sink(deliver));
```

The scheduler has one sink and the host owns it, so the economy cannot take it for itself.

## Testing

`tools/dev.ps1 test -Preset msvc-debug -Filter economy`. No case opens a device, and the 29 of them take under two seconds in `msvc-debug`. Each rule below was taken out of the code once and its case seen to fail (2026-12-23).

- **The arithmetic** (`tests/decay_tests.cpp`): each table entry squared is the one before it; a half after a half-life, both signs; down to zero without a rise; one step against 720, inside the bound; the largest deviation and the longest half-life; the curve's points, between them and outside them.
- **The economy alone** (`tests/economy_tests.cpp`): one step of a month and 720 of an hour to the same bytes, and a fast-forward to the same again; two thousand random pushes inside the range with every loss counted; a push that settles in ten half-lives and leaves the list; ten thousand random transfers with the sum unchanged; refusals that move nothing; a price up on a halved stock, under its bound, and back; standings one way and both; the largest legal values and one past them; the ledger and the counts of what was lost stopping at their ends; a push and a step that allocate nothing.
- **On the bus** (`tests/economy_bus_tests.cpp`): a crossing said in the same phase; an answer to a word said from a handler a tick later; a game's event through a table; five rules listed in two orders answering one word in the order of their ids; two economies cut at the depth cap and settling; the hourly step under the scheduler; the step's own word answered in its tick and the answer's word a tick later; no two events with one key and the same bytes with no job system, one worker and four.

There is no bench: the step runs once a game hour over what is away from rest, and a push is a search and a decay, so there is no hot path to hold.

## What is left open

- **Not saved.** The state can be listed and hashed, not written to a store or read back. A game that saves today loses its economy.
- **Not installed in a host**, and nothing in the tree makes a bus yet ([events](events.md#what-is-left-open)).
- **Not served over the protocol**, so an agent cannot read a price or a ledger.
- **Definitions are code.** There is no document type for a good, a price or a rule.
- **Nothing is ever removed**: a variable or an account stays for the economy's life.
- **No storage in the sense of the literature**: nobody buys cheap to sell dear ([the grounding page](../experiments/economy-grounding.md#a-short-stock-and-a-dear-price)).

## Capability contract (ADR-0027)

One module in `domain/`, `OPTIONAL` (`ENGINE_WITH_ECONOMY`), over `sim` and `events`; `events` is a capability, so the edge is declared (`engine_capability_requires(economy events)`) and switching the bus off switches this off. Registration points: schema types (`economy.schema`), one system in the scheduler's table and one periodic and one summarizer on its wheel (`install`), a subscriber and a source on the bus (`attach`), a tunable. No render pass, no derived data, no protocol method. LOD policy and determinism stance above. **Zero cost when unused: no instances.**

## Choices with costs either way

- **A value worked out when asked, not stored each step**: costs a decay (up to 31 multiplications) at every read, buys a state that does not depend on the step and a fast-forward for nothing.
- **Integers in thousandths**: costs range, and an amount under a thousandth cannot be said; buys the same bytes on every machine and a conservation check that is an equality.
- **A push saturates and a call refuses**: two rules for one stock; the alternative is an event that silently did nothing.
- **Names in one sorted array**: a definition is linear in what is already defined, which is cold; a push is a binary search.
- **Bands from the baseline and not from the target**: a price resting dear in a famine reports a high band for as long as it lasts, which is what a listener wants to know; the band does not say how far it is from settling, and `Changed` carries the target for that.
