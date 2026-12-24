# S54: what a price, a stock and a standing do when nothing pushes them

Grounding for the `economy` capability ([its page](../subsystems/economy.md); [05 §5.7](../plan/05-simulation.md)). It asks four things of the literature: whether a price that is out of line comes back and along what curve, how fast, how a price answers a short stock, and whether any of it needs simulated traders. Read 2026-12-22 on the public web, most of it at second hand or as an abstract; each entry says how far. Every page was read through a fetch tool, which answers from a page's text and does not show it whole. The rules that follow from it are built, and their cases green in `msvc-debug`, since 2026-12-23.

No number below is taken from code. The papers are under their publishers' copyright; what is taken from them is a finding or a printed figure, with its citation.

## What is taken, and what is chosen

| In the engine | Rests on | Kind |
|---|---|---|
| A deviation from a target shrinks in proportion to itself | Samuelson's adjustment equation, made linear near its equilibrium | derived here; no source states the half-life form |
| A half-life is what a designer gives | Cashin, Liang and McDermott measure persistence as a half-life | the measure is theirs; every value is the game's |
| A price's target rises as the stock falls short of the need | the competitive storage model; the King-Davenant schedule | the direction is theirs |
| `davenant_curve()`: 1.3, 1.8, 2.6, 3.8, 5.5 at 0.9 to 0.5 of the common supply | the schedule as Jevons prints it | printed figures; reading a harvest's share as a stock's cover of a need is a choice |
| The curve level above full cover and below half | nothing: the schedule has no figure there | a choice |
| A price bounded above and below | nothing | a choice, so a push cannot carry a price anywhere |
| Aggregates, no simulated traders | Gode and Sunder, by inference | an inference; see below |
| Standings between parties | no source was looked for | a bounded value like the rest; what moves it is the game's |

There is **no default half-life, no default band and no default curve** in the code: a caller names each, because nothing read here gives a number for one.

## A price that is out of line comes back

**Samuelson, "The Stability of Equilibrium: Comparative Statics and Dynamics", Econometrica 9(2), 1941, 97-120.** The paper was not read. The encyclopedia.com article ["Tâtonnement"](https://encyclopedia.com/social-sciences/applied-and-social-sciences-magazines/tatonnement) (International Encyclopedia of the Social Sciences) was read as text; it cites page 102 for the rule that a price's rate of change is in proportion to demand less supply. Its equation is an image that did not come through.

What follows is worked here. With excess demand E(p) and speed H, dp/dt = H E(p). Near an equilibrium p*, E(p) ≈ E'(p*) (p − p*), with E' below zero where the equilibrium is stable. So the deviation d = p − p* obeys dd/dt = −λ d with λ = −H E'(p*), and d(t) = d(0) e^(−λt) = d(0) 2^(−t/h), with **h = ln 2 / λ**. The economy uses that form for every variable. Two limits: it is a statement near the equilibrium, used here at any distance; and it is a law for a price, used here for a standing as well because a designer wants the same dial.

## How fast

**Cashin, Liang and McDermott, "How Persistent Are Shocks to World Commodity Prices?", IMF Staff Papers 47(2), 2000.** The abstract was read, and the authors' own article on the work in Finance & Development, September 1999, whole except for its table, which is an image. Monthly prices from 1957 to 1998; the half-life is the time until half of a shock's effect is gone. Of 44 price indices, 27 have a half-life over five years, and of the 17 under it only seven are under one year. Tea is named at 7 to 21 months.

So real world-market prices settle over years. A game that wants a town's bread dear for a fortnight after a fire is choosing a local shortage's pace, not a commodity market's, and no source read here gives a figure for that. The half-life is therefore an input with no default.

## A short stock and a dear price

**Deaton and Laroque, "On the Behaviour of Commodity Prices", Review of Economic Studies 59(1), 1992, 1-23** ([record](https://econpapers.repec.org/RePEc:oup:restud:v:59:y:1992:i:1:p:1-23.), doi 10.2307/2297923). Abstract only; two copies of the paper refused the reader. Thirteen commodities. A market as a whole cannot hold a stock below zero, and that makes prices nonlinear: long quiet spells, and rare violent spikes. The authors say the model does not explain all of the prices' autocorrelation.

**Arseneau and Leduc, "Commodity Price Movements in a General Equilibrium Model of Storage", International Finance Discussion Papers 1054, Board of Governors of the Federal Reserve System, August 2012** ([the paper as a page](https://www.federalreserve.gov/pubs/ifdp/2012/1054/ifdp1054.htm)). Three parts were read: sections 2.2.2, 3.2.1 and 4.

- Section 2.2.2, equations 13 and 14: with stock in hand the price is tied to the discounted expected price less the cost of storage; with none, the price can stand above that.
- Section 3.2.1: the model's simulated prices spike now and then, after a bad supply shock that empties the stocks.
- Section 4, its opening: the storage model has prices answer a bad supply shock most when stocks are low.

These are what a model does, not a measurement.

What is taken is the shape: a price that answers the stock's cover of the need, little when there is plenty and steeply when there is not, and a stock that is never below zero. **What is not built is storage itself**: nobody in the engine buys cheap to sell dear, so the model's quiet spells, which come from stocks being carried over, are not produced. A game that wants them moves stock by its own rules.

### The King-Davenant schedule

Davenant printed, in 1699, how far the price of corn rises when a harvest falls short; the work is often given to Gregory King, and which of the two made it is disputed. Two pages were compared and agree:

| Harvest, of the common one | 1.0 | 0.9 | 0.8 | 0.7 | 0.6 | 0.5 |
|---|---|---|---|---|---|---|
| Price, of the common one | 1.0 | 1.3 | 1.8 | 2.6 | 3.8 | 5.5 |

- Jevons, *The Theory of Political Economy*, at [econlib](https://www.econlib.org/library/YPDBooks/Jevons/jvnPE.html?chapter_num=8), read for the passage: the table above, and his fit price = 0.824 / (harvest − 0.12)², which gives 1.06, 1.35, 1.78, 2.45, 3.58 and 5.71. He remarks that a price does not sink to nothing in plenty.
- [The History of Economic Thought's page](https://www.hetwebsite.net/het/essays/theorem/kingdavenant.htm), read whole: the same as defects and rises (1 tenth raises the price 3 tenths, 2 raise it 8, 3 raise it 16, 4 raise it 28, 5 raise it 45).

It is a harvest against a price, for one crop in one country, and its makers' method is not known. The engine offers it as a named curve through the six printed points, with straight lines between them. It does not offer Jevons's formula: that needs a division by a square and is his smoothing of the same six numbers.

## No simulated traders

**Gode and Sunder, "Allocative Efficiency of Markets with Zero-Intelligence Traders", Journal of Political Economy 101(1), 1993, 119-137** ([record](https://econpapers.repec.org/RePEc:ucp:jpolec:v:101:y:1993:i:1:p:119-37), doi 10.1086/261868). Abstract only. Traders bidding at random, held only to their budgets, bring a double auction near its full allocative efficiency; the efficiency comes from the market's rules and not from the traders' wit.

The step from there to an engine with **no** traders is this page's and not theirs: if what the traders think matters little to the outcome, a game that wants the outcome can state it. It says nothing about how an aggregate should move, and it is about efficiency, not prices over time. The plan had already asked for systems that cost what their aggregates cost and not what the population does ([05](../plan/05-simulation.md)); this is support for the choice, not its proof.

## Not found, or not read

- The body of Samuelson's, Deaton and Laroque's, and Gode and Sunder's papers.
- Any measured half-life for a town's or a region's local shortage.
- Any grounding for standings between factions; none was looked for.
- Any figure for cover above a full need, or under half of one.
