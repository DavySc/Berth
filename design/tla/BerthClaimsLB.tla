---------------------------- MODULE BerthClaimsLB ----------------------------
(***************************************************************************)
(* The mechanism `lb` ships (design/tasks.md), checked against the same    *)
(* three properties as BerthClaims.tla, which modelled a watcher.          *)
(*                                                                         *)
(* Differences from the watcher model:                                     *)
(*  - no watcher: every lb command first asks Berth which panes live and   *)
(*    releases the claims of the dead (Sweep). Berth's board runs lb on    *)
(*    every pane event, so Sweep keeps happening: WF(Sweep).               *)
(*  - a claim is two steps, as it is in practice: ClaimBegin reads Berth,  *)
(*    ClaimCommit writes in one SQLite transaction. The pane may exit in   *)
(*    between (it needs lb to outlive its pane's program, which the job    *)
(*    object makes rare, but not impossible).                              *)
(*  - Sweeper = FALSE is the old design with only exited events and a      *)
(*    reconnect: with the two-step claim it leaves a claim on a dead pane  *)
(*    forever (StaleClaimsCleared fails).                                  *)
(* Keys always include the host (KeyedByEpoch = TRUE); BerthClaims.tla has *)
(* the run without.                                                        *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS Tasks, MaxPane, MaxEpoch, KeyedByEpoch, Sweeper

None    == "none"
PaneIds == 1..MaxPane
Inst    == [pane : PaneIds, epoch : 1..MaxEpoch]
NoClaim == [pane |-> 0, epoch |-> 0]

VARIABLES
  epoch,     \* incarnation of the running Berth host
  live,      \* pane ids alive in the running host
  nextId,    \* next pane id the host hands out
  claim,     \* the store: task -> pane instance that claimed it
  agentOn,   \* what the agent in each pane is actually working on
  watching,  \* is the watcher connected to `berthctl events`?
  events,    \* exited events delivered to the watcher, not yet handled
  pend       \* ClaimBegin done, ClaimCommit not yet: pane -> task

vars == <<epoch, live, nextId, claim, agentOn, watching, events, pend>>

TypeOK ==
  /\ epoch \in 1..MaxEpoch
  /\ live \subseteq PaneIds
  /\ nextId \in 1..(MaxPane + 1)
  /\ claim \in [Tasks -> Inst \cup {NoClaim}]
  /\ agentOn \in [PaneIds -> Tasks \cup {None}]
  /\ watching \in BOOLEAN
  /\ events \in Seq(Inst)
  /\ pend \in [PaneIds -> Tasks \cup {None}]

\* The truth: this exact pane instance is running now.
TrulyAlive(c) == c.epoch = epoch /\ c.pane \in live

\* What the store and watcher can see through `berthctl ls`.
LooksAlive(c) == c.pane \in live /\ (KeyedByEpoch => c.epoch = epoch)

\* Is this claim the caller's own, as far as the store can tell?
Mine(c, p) == c.pane = p /\ (KeyedByEpoch => c.epoch = epoch)

Stale(t) == claim[t] # NoClaim /\ ~TrulyAlive(claim[t])

Init ==
  /\ epoch = 1
  /\ live = {}
  /\ nextId = 1
  /\ claim = [t \in Tasks |-> NoClaim]
  /\ agentOn = [p \in PaneIds |-> None]
  /\ watching = FALSE
  /\ events = <<>>
  /\ pend = [p \in PaneIds |-> None]

\* A new pane opens.
Spawn ==
  /\ nextId <= MaxPane
  /\ live' = live \cup {nextId}
  /\ nextId' = nextId + 1
  /\ UNCHANGED <<epoch, claim, agentOn, watching, events, pend>>

\* lb start, step 1: the agent reads Berth and finds the task free (or its holder dead).
ClaimBegin(p, t) ==
  /\ p \in live
  /\ agentOn[p] = None
  /\ pend[p] = None
  /\ \/ claim[t] = NoClaim
     \/ ~LooksAlive(claim[t])
     \/ Mine(claim[t], p)
  /\ pend' = [pend EXCEPT ![p] = t]
  /\ UNCHANGED <<epoch, live, nextId, claim, agentOn, watching, events>>

\* Step 2: one SQLite transaction: check again against the store, then write. Berth is not
\* asked inside it, so the pane may be gone by now.
ClaimCommit(p) ==
  /\ pend[p] # None
  /\ LET t == pend[p] IN
       /\ \/ claim[t] = NoClaim
          \/ Mine(claim[t], p)
          \/ ~LooksAlive(claim[t])
       /\ claim' = [claim EXCEPT ![t] = [pane |-> p, epoch |-> epoch]]
       /\ agentOn' = IF p \in live THEN [agentOn EXCEPT ![p] = t] ELSE agentOn
  /\ pend' = [pend EXCEPT ![p] = None]
  /\ UNCHANGED <<epoch, live, nextId, watching, events>>

\* The agent gave up between the steps, or its pane went: the transaction does not happen.
ClaimLost(p) ==
  /\ pend[p] # None
  /\ pend' = [pend EXCEPT ![p] = None]
  /\ UNCHANGED <<epoch, live, nextId, claim, agentOn, watching, events>>

\* Every lb command (and the one after each claim): ask Berth, release the dead.
Sweep ==
  /\ claim' = [t \in Tasks |-> IF claim[t] # NoClaim /\ ~LooksAlive(claim[t]) THEN NoClaim ELSE claim[t]]
  /\ UNCHANGED <<epoch, live, nextId, agentOn, watching, events, pend>>

\* The agent finishes or stops: it releases its claim if the store still says it is its own.
Release(p) ==
  /\ p \in live
  /\ agentOn[p] # None
  /\ LET t == agentOn[p] IN
       claim' = IF Mine(claim[t], p) THEN [claim EXCEPT ![t] = NoClaim] ELSE claim
  /\ agentOn' = [agentOn EXCEPT ![p] = None]
  /\ UNCHANGED <<epoch, live, nextId, watching, events, pend>>

\* Claude Code exits but the shell stays: the claim is "parked" on the pane.
AgentQuit(p) ==
  /\ p \in live
  /\ agentOn[p] # None
  /\ agentOn' = [agentOn EXCEPT ![p] = None]
  /\ UNCHANGED <<epoch, live, nextId, claim, watching, events, pend>>

\* The pane closes. The watcher hears about it only if it is connected.
Exit(p) ==
  /\ p \in live
  /\ live' = live \ {p}
  /\ agentOn' = [agentOn EXCEPT ![p] = None]
  /\ events' = IF watching THEN Append(events, [pane |-> p, epoch |-> epoch]) ELSE events
  /\ UNCHANGED <<epoch, nextId, claim, watching, pend>>

\* berth --kill, sign-out or reboot: every pane dies with no exited events,
\* the watcher's connection ends, and pane ids start at 1 again.
HostRestart ==
  /\ epoch < MaxEpoch
  /\ epoch' = epoch + 1
  /\ live' = {}
  /\ nextId' = 1
  /\ agentOn' = [p \in PaneIds |-> None]
  /\ watching' = FALSE
  /\ events' = <<>>
  /\ pend' = [p \in PaneIds |-> None]
  /\ UNCHANGED claim

\* The watcher (re)connects: list first, release what is not there, then follow events.
WatcherConnect ==
  /\ ~watching
  /\ watching' = TRUE
  /\ claim' = [t \in Tasks |->
                 IF claim[t] # NoClaim /\ ~LooksAlive(claim[t]) THEN NoClaim ELSE claim[t]]
  /\ UNCHANGED <<epoch, live, nextId, agentOn, events, pend>>

\* The watcher crashes; undelivered events are lost.
WatcherDrop ==
  /\ watching
  /\ watching' = FALSE
  /\ events' = <<>>
  /\ UNCHANGED <<epoch, live, nextId, claim, agentOn, pend>>

\* The watcher handles one exited event.
HandleExit ==
  /\ watching
  /\ events # <<>>
  /\ LET e == Head(events) IN
       claim' = [t \in Tasks |->
                   IF claim[t].pane = e.pane /\ (KeyedByEpoch => claim[t].epoch = e.epoch)
                   THEN NoClaim ELSE claim[t]]
  /\ events' = Tail(events)
  /\ UNCHANGED <<epoch, live, nextId, agentOn, watching, pend>>

Next ==
  \/ Spawn
  \/ \E p \in PaneIds, t \in Tasks : ClaimBegin(p, t)
  \/ \E p \in PaneIds : ClaimCommit(p) \/ ClaimLost(p) \/ Release(p) \/ AgentQuit(p) \/ Exit(p)
  \/ (Sweeper /\ Sweep)
  \/ HostRestart
  \/ WatcherConnect
  \/ WatcherDrop
  \/ HandleExit

Spec == Init /\ [][Next]_vars /\ WF_vars(WatcherConnect) /\ WF_vars(HandleExit)
          /\ (Sweeper => WF_vars(Sweep))

-----------------------------------------------------------------------------
\* 1. One live agent per task.
OneAgentPerTask ==
  \A t \in Tasks : Cardinality({p \in live : agentOn[p] = t}) <= 1

\* 2. Whatever the board's liveness check vouches for is really alive.
NoGhostRunning ==
  \A t \in Tasks : (claim[t] # NoClaim /\ LooksAlive(claim[t])) => TrulyAlive(claim[t])

\* 3. Claims on dead pane instances are eventually released.
StaleClaimsCleared == \A t \in Tasks : Stale(t) ~> ~Stale(t)
=============================================================================
