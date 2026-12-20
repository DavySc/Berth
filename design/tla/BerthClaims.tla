---------------------------- MODULE BerthClaims ----------------------------
(***************************************************************************)
(* Task claims tied to Berth pane lifetime.                                *)
(*                                                                         *)
(* Property, stated before the mechanism:                                  *)
(*   1. No task is worked on by two live agents at once.                   *)
(*   2. The board never vouches for a pane that no longer exists: if it    *)
(*      says "#57 runs in pane 3", that pane instance is alive.            *)
(*   3. A claim whose pane instance has died is eventually released,       *)
(*      even if the watcher was down or the host restarted.                *)
(*                                                                         *)
(* Mechanism: the task store keeps claim[t] = the pane that claimed t.     *)
(* A watcher follows `berthctl events` and releases claims on `exited`;    *)
(* on every (re)connect it lists the panes and releases claims whose pane  *)
(* is not there. Pane ids only grow within one host, but a new host        *)
(* starts again at 1 (session.c: next_id = 1).                             *)
(*                                                                         *)
(* KeyedByEpoch = TRUE : claims and checks include the host's incarnation  *)
(*                       (a nonce berthctl ls would have to report).       *)
(* KeyedByEpoch = FALSE: claims are keyed by pane id alone.                *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS Tasks, MaxPane, MaxEpoch, KeyedByEpoch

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
  events     \* exited events delivered to the watcher, not yet handled

vars == <<epoch, live, nextId, claim, agentOn, watching, events>>

TypeOK ==
  /\ epoch \in 1..MaxEpoch
  /\ live \subseteq PaneIds
  /\ nextId \in 1..(MaxPane + 1)
  /\ claim \in [Tasks -> Inst \cup {NoClaim}]
  /\ agentOn \in [PaneIds -> Tasks \cup {None}]
  /\ watching \in BOOLEAN
  /\ events \in Seq(Inst)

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

\* A new pane opens.
Spawn ==
  /\ nextId <= MaxPane
  /\ live' = live \cup {nextId}
  /\ nextId' = nextId + 1
  /\ UNCHANGED <<epoch, claim, agentOn, watching, events>>

\* An agent in pane p claims task t: one atomic compare-and-set in SQLite.
\* Allowed when the task is free, its holder looks dead, or it is this pane's own.
Claim(p, t) ==
  /\ p \in live
  /\ agentOn[p] = None
  /\ \/ claim[t] = NoClaim
     \/ ~LooksAlive(claim[t])
     \/ Mine(claim[t], p)
  /\ claim' = [claim EXCEPT ![t] = [pane |-> p, epoch |-> epoch]]
  /\ agentOn' = [agentOn EXCEPT ![p] = t]
  /\ UNCHANGED <<epoch, live, nextId, watching, events>>

\* The agent finishes or stops: it releases its claim if the store still says it is its own.
Release(p) ==
  /\ p \in live
  /\ agentOn[p] # None
  /\ LET t == agentOn[p] IN
       claim' = IF Mine(claim[t], p) THEN [claim EXCEPT ![t] = NoClaim] ELSE claim
  /\ agentOn' = [agentOn EXCEPT ![p] = None]
  /\ UNCHANGED <<epoch, live, nextId, watching, events>>

\* Claude Code exits but the shell stays: the claim is "parked" on the pane.
AgentQuit(p) ==
  /\ p \in live
  /\ agentOn[p] # None
  /\ agentOn' = [agentOn EXCEPT ![p] = None]
  /\ UNCHANGED <<epoch, live, nextId, claim, watching, events>>

\* The pane closes. The watcher hears about it only if it is connected.
Exit(p) ==
  /\ p \in live
  /\ live' = live \ {p}
  /\ agentOn' = [agentOn EXCEPT ![p] = None]
  /\ events' = IF watching THEN Append(events, [pane |-> p, epoch |-> epoch]) ELSE events
  /\ UNCHANGED <<epoch, nextId, claim, watching>>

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
  /\ UNCHANGED claim

\* The watcher (re)connects: list first, release what is not there, then follow events.
WatcherConnect ==
  /\ ~watching
  /\ watching' = TRUE
  /\ claim' = [t \in Tasks |->
                 IF claim[t] # NoClaim /\ ~LooksAlive(claim[t]) THEN NoClaim ELSE claim[t]]
  /\ UNCHANGED <<epoch, live, nextId, agentOn, events>>

\* The watcher crashes; undelivered events are lost.
WatcherDrop ==
  /\ watching
  /\ watching' = FALSE
  /\ events' = <<>>
  /\ UNCHANGED <<epoch, live, nextId, claim, agentOn>>

\* The watcher handles one exited event.
HandleExit ==
  /\ watching
  /\ events # <<>>
  /\ LET e == Head(events) IN
       claim' = [t \in Tasks |->
                   IF claim[t].pane = e.pane /\ (KeyedByEpoch => claim[t].epoch = e.epoch)
                   THEN NoClaim ELSE claim[t]]
  /\ events' = Tail(events)
  /\ UNCHANGED <<epoch, live, nextId, agentOn, watching>>

Next ==
  \/ Spawn
  \/ \E p \in PaneIds, t \in Tasks : Claim(p, t)
  \/ \E p \in PaneIds : Release(p) \/ AgentQuit(p) \/ Exit(p)
  \/ HostRestart
  \/ WatcherConnect
  \/ WatcherDrop
  \/ HandleExit

Spec == Init /\ [][Next]_vars /\ WF_vars(WatcherConnect) /\ WF_vars(HandleExit)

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
