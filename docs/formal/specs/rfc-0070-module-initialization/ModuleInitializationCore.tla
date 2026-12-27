---- MODULE ModuleInitializationCore ----
EXTENDS Naturals, Integers, Sequences, FiniteSets, TLC

CONSTANT ModuleBound, ActionBound, DepthBound, Fault

(*
 * Protocol model for RFC 0070 module initialization.
 *
 * The model is deliberately finite and scenario based.  Module and action
 * identifiers are integer model values.  ModuleKeyBytes and the declaration
 * byte/ordering-key fields represent the canonical encoded comparators from
 * the RFC; their numeric ranks are not used as a substitute for the bytewise
 * comparison operator below.
 *)

VARIABLE state

vars == <<state>>

AllScenarioNames ==
    {
        "diamond",
        "independent",
        "import_cycle",
        "reexport_cycle",
        "init_self_cycle",
        "panic_mid_dag",
        "const_only",
        "init_only",
        "fallback_let",
        "fallback_mut",
        "fallback_const",
        "baseline_fallback",
        "invalid_named",
        "five_module_order"
    }

ScenarioModules(s) ==
    IF s = "five_module_order" THEN {1, 2, 3, 4, 5}
    ELSE IF s = "diamond" \/ s = "panic_mid_dag" THEN {1, 2, 3, 4}
    ELSE IF s = "init_only" \/ s = "independent" THEN {1, 2, 3}
    ELSE IF s = "fallback_let" \/ s = "fallback_mut" \/ s = "fallback_const" \/ s = "invalid_named" THEN {1, 2}
    ELSE IF s = "baseline_fallback" THEN {1}
    ELSE {1, 2}

ScenarioActions(s) ==
    IF s = "five_module_order" THEN {1, 2, 3, 4, 5, 6, 7, 8}
    ELSE IF s = "diamond" \/ s = "panic_mid_dag" THEN {1, 2, 3, 4, 5, 6}
    ELSE IF s = "independent" THEN {1, 2, 3, 4}
    ELSE IF s = "init_only" THEN {1, 2, 3, 4}
    ELSE IF s = "fallback_let" \/ s = "fallback_mut" \/ s = "fallback_const"
        \/ s = "invalid_named" THEN {1, 2, 3}
    ELSE {}

Scenarios ==
    {
        s \in AllScenarioNames :
            Cardinality(ScenarioModules(s)) <= ModuleBound
            /\ Cardinality(ScenarioActions(s)) <= ActionBound
    }

ModuleKeyBytes(m) ==
    IF m = 1 THEN <<109, 107, 98>>
    ELSE IF m = 2 THEN <<109, 107, 97>>
    ELSE IF m = 3 THEN <<109, 107, 99>>
    ELSE IF m = 4 THEN <<109, 107, 100>>
    ELSE <<109, 107, 101>>

ModuleDigest(m) == "digest-" \o ToString(m)

ModuleInitSymbol(m) == "zom.module.init." \o ModuleDigest(m)

CoordinatorSymbol == "zom.module_init"

RECURSIVE ByteSeqLess(_, _)
ByteSeqLess(x, y) ==
    IF Len(x) = 0 THEN Len(y) > 0
    ELSE IF Len(y) = 0 THEN FALSE
    ELSE IF Head(x) < Head(y) THEN TRUE
    ELSE IF Head(x) > Head(y) THEN FALSE
    ELSE ByteSeqLess(Tail(x), Tail(y))

ModuleKeyLess(a, b) ==
    ByteSeqLess(ModuleKeyBytes(a), ModuleKeyBytes(b))

LastSeq(seq) ==
    seq[Len(seq)]

ActionModule(a) ==
    IF a = 1 \/ a = 2 THEN 1
    ELSE IF a = 3 THEN 2
    ELSE IF a = 4 \/ a = 5 THEN 3
    ELSE IF a = 6 THEN 4
    ELSE 5

ActionByteStart(a) ==
    IF a = 1 \/ a = 2 THEN 100
    ELSE IF a = 3 THEN 200
    ELSE IF a = 4 THEN 300
    ELSE IF a = 5 THEN 400
    ELSE IF a = 6 THEN 500
    ELSE 600

(* The two module-one declarations intentionally use reversed identifiers:
 * byteStart is equal and the unsigned bytewise key decides the order. *)
ActionOrderingKey(a) ==
    IF a = 1 THEN <<200>>
    ELSE IF a = 2 THEN <<129>>
    ELSE IF a = 3 THEN <<109, 50>>
    ELSE IF a = 4 THEN <<200>>
    ELSE IF a = 5 THEN <<129>>
    ELSE IF a = 6 THEN <<109, 52>>
    ELSE IF a = 7 THEN <<109, 53, 98>>
    ELSE <<109, 53, 97>>

ActionSourceLess(a, b) ==
    IF ActionByteStart(a) < ActionByteStart(b) THEN TRUE
    ELSE IF ActionByteStart(a) > ActionByteStart(b) THEN FALSE
    ELSE ByteSeqLess(ActionOrderingKey(a), ActionOrderingKey(b))

CallableModules(s) ==
    {
        m \in ScenarioModules(s) :
            \E a \in ScenarioActions(s) : ActionModule(a) = m
    }

(* Import edges are importer -> imported.  The third component is the edge
 * kind: "import" or "reexport". *)
ImportEdges(s) ==
    IF s = "import_cycle" THEN
        {<<1, 2, "import">>, <<2, 1, "import">>}
    ELSE IF s = "reexport_cycle" THEN
        {<<1, 2, "import">>, <<2, 1, "reexport">>}
    ELSE IF s = "init_self_cycle" THEN
        {<<2, 1, "import">>}
    ELSE IF s = "diamond" \/ s = "panic_mid_dag" \/ s = "five_module_order" THEN
        {
            <<2, 1, "import">>,
            <<3, 1, "import">>,
            <<4, 2, "import">>,
            <<4, 3, "import">>
        }
    ELSE {}

ImportRel(s) ==
    {<<e[1], e[2]>> : e \in ImportEdges(s)}

ReexportRel(s) ==
    {
        <<e[1], e[2]>> :
            e \in {
                e0 \in ImportEdges(s) :
                    e0[3] = "reexport"
            }
    }

(* Initialization edges are dependency -> dependent. *)
InitEdges(s) ==
    IF s = "init_self_cycle" THEN {<<1, 1>>}
    ELSE IF s = "diamond" \/ s = "panic_mid_dag" THEN
        {<<1, 2>>, <<1, 3>>, <<2, 4>>, <<3, 4>>}
    ELSE IF s = "five_module_order" THEN
        {<<1, 2>>, <<1, 3>>, <<2, 4>>, <<3, 4>>, <<4, 5>>}
    ELSE {}

ReverseEdges(edges) ==
    {<<e[2], e[1]>> : e \in edges}

EffectiveInitEdges(s) ==
    IF Fault = "dependency-direction"
    THEN ReverseEdges(InitEdges(s))
    ELSE InitEdges(s)

RECURSIVE CanReach(_, _, _, _, _)
CanReach(edges, nodes, x, y, steps) ==
    IF steps = 0 THEN x = y
    ELSE
        x = y
        \/ \E z \in nodes :
            <<x, z>> \in edges /\ CanReach(edges, nodes, z, y, steps - 1)

SeqSet(seq) ==
    {seq[i] : i \in 1..Len(seq)}

HasCycle(edges, nodes) ==
    \E x \in nodes, y \in nodes :
        <<x, y>> \in edges
        /\ CanReach(edges, nodes, y, x, Cardinality(nodes))

ForeignReexportCycle(s) ==
    \E e \in ImportEdges(s) :
        e[3] = "reexport"
        /\ CanReach(
            ImportRel(s),
            ScenarioModules(s),
            e[2],
            e[1],
            Cardinality(ScenarioModules(s))
        )

ImportCycleCode(s) ==
    IF ForeignReexportCycle(s) THEN "ZOM3014"
    ELSE IF HasCycle(ImportRel(s), ScenarioModules(s)) THEN "ZOM3011"
    ELSE "none"

InitCycleCode(s) ==
    IF HasCycle(InitEdges(s), ScenarioModules(s)) THEN "ZOM4185"
    ELSE "none"

NamedEntry(s) ==
    IF s = "invalid_named" THEN "invalid"
    ELSE IF s = "const_only" \/ s = "init_only"
        \/ s = "fallback_let" \/ s = "fallback_mut"
        \/ s = "fallback_const" \/ s = "baseline_fallback" THEN "none"
    ELSE "valid"

(* Candidate tuple: <<kind, byteStart, orderingKeyBytes, storageBacked>>. *)
FallbackCandidates(s) ==
    IF s = "fallback_let" THEN
        {<< "let", 100, <<97>>, TRUE>>, << "mut", 200, <<98>>, TRUE>>}
    ELSE IF s = "fallback_mut" THEN
        {<< "mut", 100, <<98>>, TRUE>>, << "let", 200, <<97>>, TRUE>>}
    ELSE IF s = "fallback_const" THEN
        {<< "const", 100, <<99>>, FALSE>>, << "mut", 200, <<98>>, TRUE>>}
    ELSE IF s = "baseline_fallback" THEN
        {<< "let", 100, <<97>>, TRUE>>}
    ELSE IF s = "invalid_named" THEN
        {<< "mut", 100, <<98>>, TRUE>>}
    ELSE {}

FallbackCandidateBefore(c, d) ==
    c[2] < d[2]
    \/ (
        c[2] = d[2]
        /\ ByteSeqLess(c[3], d[3])
    )

SelectedFallback(s) ==
    CHOOSE c \in FallbackCandidates(s) :
        \A d \in FallbackCandidates(s) :
            FallbackCandidateBefore(c, d) \/ c = d

SelectedFallbackKind(s) ==
    IF FallbackCandidates(s) = {} THEN "none"
    ELSE SelectedFallback(s)[1]

SelectedFallbackStorageBacked(s) ==
    IF FallbackCandidates(s) = {} THEN TRUE
    ELSE SelectedFallback(s)[4]

PanicAction(s) ==
    IF s = "panic_mid_dag" THEN 5
    ELSE 0

HasDynamicActions(s) ==
    Cardinality(ScenarioActions(s)) > 0

ModuleReady(s, m, done) ==
    \A e \in EffectiveInitEdges(s) :
        e[2] = m => e[1] \in done

(* Normative readiness reads the un-faulted InitEdges graph so a fault hook
 * that reverses scheduler edges cannot satisfy safety properties. *)
NormativeModuleReady(s, m, done) ==
    \A e \in InitEdges(s) :
        e[2] = m => e[1] \in done

ReadyCallableModules(s, doneSeq) ==
    {
        m \in CallableModules(s) :
            m \notin SeqSet(doneSeq)
            /\ ModuleReady(s, m, SeqSet(doneSeq))
    }

CallableCandidates(s, doneSeq) ==
    IF Fault = "duplicate-coordinator-call" THEN CallableModules(s)
    ELSE ReadyCallableModules(s, doneSeq)

NextCallableModule(s, doneSeq) ==
    CHOOSE m \in CallableCandidates(s, doneSeq) :
        \A n \in CallableCandidates(s, doneSeq) :
            ModuleKeyLess(m, n) \/ m = n

NextSourceAction(s, m, doneSeq) ==
    CHOOSE a \in {
        a \in ScenarioActions(s) :
            ActionModule(a) = m /\ a \notin SeqSet(doneSeq)
    } :
        \A b \in {
            b \in ScenarioActions(s) :
                ActionModule(b) = m /\ b \notin SeqSet(doneSeq)
        } :
            ActionSourceLess(a, b) \/ a = b

ModuleActionCount(s, m, doneSeq) ==
    Cardinality({
        a \in ScenarioActions(s) :
            ActionModule(a) = m /\ a \notin SeqSet(doneSeq)
    })

PrefixSet(seq, i) ==
    {seq[j] : j \in 1..i - 1}

Init ==
    \E sc \in Scenarios :
        state = [
            scenario |-> sc,
            stage |-> "pre_scc",
            modulesDone |-> <<>>,
            moduleCalls |-> <<>>,
            actionsCompleted |-> <<>>,
            coordinatorCalls |-> 0,
            coordinatorEmitted |-> FALSE,
            initSymbols |-> {},
            entryCalls |-> <<>>,
            fallbackLoads |-> <<>>,
            cleanupEvents |-> <<>>,
            atexitCalls |-> 0,
            stdioFlushes |-> 0,
            exitCode |-> -1,
            diagnostics |-> {},
            internalIncidents |-> 0,
            loweringStarted |-> FALSE,
            planVerified |-> FALSE,
            entrySelection |-> "none",
            lastEvent |-> "begin"
        ]

ImportGatePass ==
    state.stage = "pre_scc"
    /\ (ImportCycleCode(state.scenario) = "none" \/ Fault = "removed-cycle-gate")
    /\ state' = [
        state EXCEPT
            !.stage = "plan_gate",
            !.lastEvent = "gate:import:pass"
    ]

ImportGateReject ==
    state.stage = "pre_scc"
    /\ ImportCycleCode(state.scenario) # "none"
    /\ Fault # "removed-cycle-gate"
    /\ state' = [
        state EXCEPT
            !.stage = "import_rejected",
            !.diagnostics = {ImportCycleCode(state.scenario)},
            !.lastEvent = "diagnostic:" \o ImportCycleCode(state.scenario)
    ]

InitGatePass ==
    state.stage = "plan_gate"
    /\ (InitCycleCode(state.scenario) = "none" \/ Fault = "removed-cycle-gate")
    /\ state' = [
        state EXCEPT
            !.stage = "lowering",
            !.lastEvent = "gate:init:pass"
    ]

InitGateReject ==
    state.stage = "plan_gate"
    /\ InitCycleCode(state.scenario) # "none"
    /\ Fault # "removed-cycle-gate"
    /\ state' = [
        state EXCEPT
            !.stage = "init_rejected",
            !.diagnostics = {"ZOM4185"},
            !.lastEvent = "diagnostic:ZOM4185"
    ]

LowerPlan ==
    state.stage = "lowering"
    /\ state' = [
        state EXCEPT
            !.stage = "entry_selection",
            !.planVerified = TRUE,
            !.loweringStarted = TRUE,
            !.lastEvent = "plan:verified"
    ]

SelectDynamicCoordinator ==
    state.stage = "entry_selection"
    /\ HasDynamicActions(state.scenario)
    /\ (
        NamedEntry(state.scenario) # "invalid"
        \/ Fault = "invalid-entry-uses-fallback"
    )
    /\ state' = [
        state EXCEPT
            !.coordinatorEmitted = TRUE,
            !.coordinatorCalls = 1,
            !.initSymbols = {
                ModuleInitSymbol(m) : m \in CallableModules(state.scenario)
            },
            !.entrySelection =
                IF NamedEntry(state.scenario) = "valid" THEN "named_valid"
                ELSE IF SelectedFallbackKind(state.scenario) # "none" THEN
                    SelectedFallbackKind(state.scenario)
                ELSE "init_only",
            !.stage = "coordinator_init",
            !.lastEvent = "coordinator:emit"
    ]

BlockInvalidEntry ==
    state.stage = "entry_selection"
    /\ NamedEntry(state.scenario) = "invalid"
    /\ Fault # "invalid-entry-uses-fallback"
    /\ state' = [
        state EXCEPT
            !.initSymbols = {
                ModuleInitSymbol(m) : m \in CallableModules(state.scenario)
            },
            !.entrySelection = "named_invalid",
            !.stage = "entry_blocked",
            !.lastEvent = "entry:invalid:blocked"
    ]

SelectBaselineEntry ==
    state.stage = "entry_selection"
    /\ ~HasDynamicActions(state.scenario)
    /\ NamedEntry(state.scenario) = "valid"
    /\ state' = [
        state EXCEPT
            !.entrySelection = "named_valid",
            !.stage = "baseline_entry",
            !.lastEvent = "baseline:entry-adapted"
    ]

SelectBaselineFallback ==
    state.stage = "entry_selection"
    /\ ~HasDynamicActions(state.scenario)
    /\ NamedEntry(state.scenario) = "none"
    /\ SelectedFallbackKind(state.scenario) # "none"
    /\ state' = [
        state EXCEPT
            !.entrySelection = SelectedFallbackKind(state.scenario),
            !.stage = "baseline_entry",
            !.lastEvent = "baseline:fallback-adapted:"
                \o SelectedFallbackKind(state.scenario)
    ]

SelectObjectOnly ==
    state.stage = "entry_selection"
    /\ ~HasDynamicActions(state.scenario)
    /\ NamedEntry(state.scenario) = "none"
    /\ SelectedFallbackKind(state.scenario) = "none"
    /\ state' = [
        state EXCEPT
            !.coordinatorEmitted = FALSE,
            !.stage = "object_only",
            !.lastEvent = "object:no-coordinator"
    ]

CallNextModule ==
    state.stage = "coordinator_init"
    /\ NextCallableModule(
        state.scenario,
        state.moduleCalls
    ) \in CallableModules(state.scenario)
    /\ state' = [
        state EXCEPT
            !.moduleCalls = Append(
                state.moduleCalls,
                NextCallableModule(state.scenario, state.moduleCalls)
            ),
            !.stage = "module_action",
            !.lastEvent = "module:call:" \o ToString(
                NextCallableModule(state.scenario, state.moduleCalls)
            )
    ]

PanicActionStep ==
    state.stage = "module_action"
    /\ PanicAction(state.scenario) > 0
    /\ NextSourceAction(
        state.scenario,
        LastSeq(state.moduleCalls),
        state.actionsCompleted
    ) = PanicAction(state.scenario)
    /\ Fault # "panic-continues"
    /\ state' = [
        state EXCEPT
            !.stage = "panic_abort",
            !.exitCode = 101,
            !.lastEvent = "panic:exit:101"
    ]

CompleteNonLastAction ==
    state.stage = "module_action"
    /\ (
        Fault = "panic-continues"
        \/ PanicAction(state.scenario) # NextSourceAction(
            state.scenario,
            LastSeq(state.moduleCalls),
            state.actionsCompleted
        )
    )
    /\ ModuleActionCount(
        state.scenario,
        LastSeq(state.moduleCalls),
        state.actionsCompleted
    ) > 1
    /\ state' = [
        state EXCEPT
            !.actionsCompleted = Append(
                state.actionsCompleted,
                NextSourceAction(
                    state.scenario,
                    LastSeq(state.moduleCalls),
                    state.actionsCompleted
                )
            ),
            !.lastEvent = "action:complete:" \o ToString(
                NextSourceAction(
                    state.scenario,
                    LastSeq(state.moduleCalls),
                    state.actionsCompleted
                )
            )
    ]

CompleteLastAction ==
    state.stage = "module_action"
    /\ (
        Fault = "panic-continues"
        \/ PanicAction(state.scenario) # NextSourceAction(
            state.scenario,
            LastSeq(state.moduleCalls),
            state.actionsCompleted
        )
    )
    /\ ModuleActionCount(
        state.scenario,
        LastSeq(state.moduleCalls),
        state.actionsCompleted
    ) = 1
    /\ state' = [
        state EXCEPT
            !.actionsCompleted = Append(
                state.actionsCompleted,
                NextSourceAction(
                    state.scenario,
                    LastSeq(state.moduleCalls),
                    state.actionsCompleted
                )
            ),
            !.stage = "module_complete",
            !.lastEvent = "action:complete:" \o ToString(
                NextSourceAction(
                    state.scenario,
                    LastSeq(state.moduleCalls),
                    state.actionsCompleted
                )
            )
    ]

CompleteModule ==
    state.stage = "module_complete"
    /\ state' = [
        state EXCEPT
            !.modulesDone = Append(
                state.modulesDone,
                LastSeq(state.moduleCalls)
            ),
            !.stage =
                IF Len(state.moduleCalls) =
                    Cardinality(CallableModules(state.scenario))
                THEN "entry_phase"
                ELSE "coordinator_init",
            !.lastEvent = "module:complete:" \o ToString(LastSeq(state.moduleCalls))
    ]

RunNamedEntry ==
    state.stage = "entry_phase"
    /\ state.entrySelection = "named_valid"
    /\ state' = [
        state EXCEPT
            !.entryCalls = Append(state.entryCalls, "main"),
            !.exitCode = 0,
            !.stage = "complete",
            !.lastEvent = "entry:call:main"
    ]

RunFallbackLoad ==
    state.stage = "entry_phase"
    /\ (
        state.entrySelection = "let"
        \/ (
            state.entrySelection = "mut"
            /\ Fault # "fallback-reinit"
        )
    )
    /\ state' = [
        state EXCEPT
            !.fallbackLoads = Append(
                state.fallbackLoads,
                "fallback:load:" \o state.entrySelection
            ),
            !.exitCode = 0,
            !.stage = "complete",
            !.lastEvent = "fallback:load:" \o state.entrySelection
    ]

RunConstMaterialize ==
    state.stage = "entry_phase"
    /\ state.entrySelection = "const"
    /\ state' = [
        state EXCEPT
            !.fallbackLoads = Append(
                state.fallbackLoads,
                "fallback:materialize:const"
            ),
            !.exitCode = 0,
            !.stage = "complete",
            !.lastEvent = "fallback:materialize:const"
    ]

ReinitializeFallback ==
    state.stage = "entry_phase"
    /\ Fault = "fallback-reinit"
    /\ state.entrySelection = "mut"
    /\ state' = [
        state EXCEPT
            !.actionsCompleted = Append(state.actionsCompleted, 1),
            !.lastEvent = "fallback:reinit:1"
    ]

RunInitOnlyReturn ==
    state.stage = "entry_phase"
    /\ state.entrySelection = "init_only"
    /\ state' = [
        state EXCEPT
            !.exitCode = 0,
            !.stage = "complete",
            !.lastEvent = "coordinator:return:0"
    ]

RunBaselineEntry ==
    state.stage = "baseline_entry"
    /\ state.entrySelection = "named_valid"
    /\ state' = [
        state EXCEPT
            !.entryCalls = Append(state.entryCalls, "main"),
            !.exitCode = 0,
            !.stage = "complete",
            !.lastEvent = "baseline:entry:main"
    ]

RunBaselineFallback ==
    state.stage = "baseline_entry"
    /\ state.entrySelection # "named_valid"
    /\ state' = [
        state EXCEPT
            !.fallbackLoads = Append(
                state.fallbackLoads,
                "baseline:fallback:" \o state.entrySelection
            ),
            !.exitCode = 0,
            !.stage = "complete",
            !.lastEvent = "baseline:fallback:" \o state.entrySelection
    ]

TerminalStutter ==
    state.stage \in {
        "complete",
        "panic_abort",
        "import_rejected",
        "init_rejected",
        "entry_blocked",
        "object_only"
    }
    /\ state' = state

Next ==
    \/ ImportGatePass
    \/ ImportGateReject
    \/ InitGatePass
    \/ InitGateReject
    \/ LowerPlan
    \/ SelectDynamicCoordinator
    \/ BlockInvalidEntry
    \/ SelectBaselineEntry
    \/ SelectBaselineFallback
    \/ SelectObjectOnly
    \/ CallNextModule
    \/ PanicActionStep
    \/ CompleteNonLastAction
    \/ CompleteLastAction
    \/ CompleteModule
    \/ RunNamedEntry
    \/ RunFallbackLoad
    \/ RunConstMaterialize
    \/ ReinitializeFallback
    \/ RunInitOnlyReturn
    \/ RunBaselineEntry
    \/ RunBaselineFallback
    \/ TerminalStutter

Progress ==
    \/ ImportGatePass
    \/ ImportGateReject
    \/ InitGatePass
    \/ InitGateReject
    \/ LowerPlan
    \/ SelectDynamicCoordinator
    \/ BlockInvalidEntry
    \/ SelectBaselineEntry
    \/ SelectBaselineFallback
    \/ SelectObjectOnly
    \/ CallNextModule
    \/ PanicActionStep
    \/ CompleteNonLastAction
    \/ CompleteLastAction
    \/ CompleteModule
    \/ RunNamedEntry
    \/ RunFallbackLoad
    \/ RunConstMaterialize
    \/ ReinitializeFallback
    \/ RunInitOnlyReturn
    \/ RunBaselineEntry
    \/ RunBaselineFallback

Spec == Init /\ [][Next]_vars /\ WF_vars(Progress)

(* Safety properties. *)

InternalIncidentCount == state.internalIncidents = 0

ImportCycleRejected ==
    ImportCycleCode(state.scenario) # "none"
    => state.stage = "pre_scc" \/ state.stage = "import_rejected"

InitCycleRejected ==
    InitCycleCode(state.scenario) # "none"
    => state.stage \in {"pre_scc", "plan_gate", "init_rejected"}

CycleRejectionBeforeLowering ==
    state.stage \in {"import_rejected", "init_rejected"}
    => state.loweringStarted = FALSE
       /\ state.planVerified = FALSE
       /\ state.moduleCalls = <<>>
       /\ state.actionsCompleted = <<>>
       /\ state.coordinatorCalls = 0
       /\ state.initSymbols = {}
       /\ state.entryCalls = <<>>
       /\ state.fallbackLoads = <<>>

ModuleCallAtMostOnce ==
    \A i \in 1..Len(state.moduleCalls) :
        \A j \in i + 1..Len(state.moduleCalls) :
            state.moduleCalls[i] # state.moduleCalls[j]

ActionAtMostOnce ==
    \A i \in 1..Len(state.actionsCompleted) :
        \A j \in i + 1..Len(state.actionsCompleted) :
            state.actionsCompleted[i] # state.actionsCompleted[j]

DependencyOrder ==
    \A i \in 1..Len(state.moduleCalls) :
        \A e \in InitEdges(state.scenario) :
            e[2] = state.moduleCalls[i]
            => e[1] \in PrefixSet(state.moduleCalls, i)

CanonicalModuleTieBreak ==
    \A i \in 1..Len(state.moduleCalls) :
        LET done == PrefixSet(state.moduleCalls, i) IN
        NormativeModuleReady(state.scenario, state.moduleCalls[i], done)
        /\ \A n \in CallableModules(state.scenario) :
            NormativeModuleReady(state.scenario, n, done)
            /\ ModuleKeyLess(n, state.moduleCalls[i])
            => n \in done

WithinModuleSourceOrdinal ==
    \A i \in 1..Len(state.actionsCompleted) :
        \A j \in i + 1..Len(state.actionsCompleted) :
            ActionModule(state.actionsCompleted[i]) =
                ActionModule(state.actionsCompleted[j])
            => ActionSourceLess(
                state.actionsCompleted[i],
                state.actionsCompleted[j]
            )

PlanVerifiedBeforeCoordinator ==
    state.coordinatorCalls > 0
    => state.planVerified = TRUE /\ state.loweringStarted = TRUE

CoordinatorCallSequence ==
    state.coordinatorCalls <= 1
    /\ (
        state.stage = "complete"
        => state.moduleCalls = state.modulesDone
           /\ Len(state.moduleCalls) =
              Cardinality(CallableModules(state.scenario))
           /\ \A m \in CallableModules(state.scenario) :
                m \in SeqSet(state.moduleCalls)
    )

DomainSeparatedInitSymbols ==
    \A symbol \in state.initSymbols :
        \E m \in CallableModules(state.scenario) :
            symbol = ModuleInitSymbol(m)

NonPanicAllExecuted ==
    state.stage = "complete"
    => PanicAction(state.scenario) = 0
       /\ \A a \in ScenarioActions(state.scenario) :
            a \in SeqSet(state.actionsCompleted)
       /\ \A m \in CallableModules(state.scenario) :
            m \in SeqSet(state.modulesDone)

NamedEntryPrecedence ==
    state.entrySelection = "named_valid"
    => state.entryCalls = <<>>
       \/ (
           state.stage = "complete"
           /\ state.entryCalls = <<"main">>
           /\ state.fallbackLoads = <<>>
           /\ Len(state.modulesDone) =
              Cardinality(CallableModules(state.scenario))
       )

InvalidNamedBlocksFallback ==
    NamedEntry(state.scenario) = "invalid"
    /\ state.loweringStarted
    => state.coordinatorEmitted = FALSE
       /\ state.coordinatorCalls = 0
       /\ state.entryCalls = <<>>
       /\ state.fallbackLoads = <<>>

FallbackInitializerNotRepeated ==
    ActionAtMostOnce
    /\ (
        state.fallbackLoads # <<>>
        => \A a \in ScenarioActions(state.scenario) :
               a \in SeqSet(state.actionsCompleted)
       )

InitOnlyDynamicCoordinator ==
    HasDynamicActions(state.scenario)
    /\ NamedEntry(state.scenario) = "none"
    /\ SelectedFallbackKind(state.scenario) = "none"
    /\ state.stage = "complete"
    => state.coordinatorEmitted = TRUE
       /\ state.coordinatorCalls = 1
       /\ state.entryCalls = <<>>
       /\ state.fallbackLoads = <<>>
       /\ state.exitCode = 0

NoDynamicNoCoordinator ==
    ~HasDynamicActions(state.scenario)
    /\ NamedEntry(state.scenario) = "none"
    /\ SelectedFallbackKind(state.scenario) = "none"
    => state.coordinatorEmitted = FALSE
       /\ state.coordinatorCalls = 0

PanicActionNeverCompletes ==
    PanicAction(state.scenario) > 0
    => PanicAction(state.scenario) \notin SeqSet(state.actionsCompleted)

PanicAbortContract ==
    state.stage = "panic_abort"
    => state.exitCode = 101
       /\ state.cleanupEvents = <<>>
       /\ state.atexitCalls = 0
       /\ state.stdioFlushes = 0
       /\ state.entryCalls = <<>>
       /\ state.fallbackLoads = <<>>
       /\ Len(state.moduleCalls) > 0
       /\ LastSeq(state.moduleCalls) =
          ActionModule(PanicAction(state.scenario))
       /\ PanicAction(state.scenario) \notin SeqSet(state.actionsCompleted)
       /\ \A m \in CallableModules(state.scenario) :
            ModuleKeyLess(
                ActionModule(PanicAction(state.scenario)),
                m
            ) => m \notin SeqSet(state.moduleCalls)

Panic101AbortPrefix ==
    PanicAbortContract

CleanupAndFlushAlwaysZero ==
    state.cleanupEvents = <<>>
    /\ state.atexitCalls = 0
    /\ state.stdioFlushes = 0

DepthWithinBound ==
    Len(state.moduleCalls) + Len(state.actionsCompleted) <= DepthBound

Safety ==
    InternalIncidentCount
    /\ ImportCycleRejected
    /\ InitCycleRejected
    /\ CycleRejectionBeforeLowering
    /\ ModuleCallAtMostOnce
    /\ ActionAtMostOnce
    /\ DependencyOrder
    /\ CanonicalModuleTieBreak
    /\ WithinModuleSourceOrdinal
    /\ PlanVerifiedBeforeCoordinator
    /\ CoordinatorCallSequence
    /\ DomainSeparatedInitSymbols
    /\ NonPanicAllExecuted
    /\ NamedEntryPrecedence
    /\ InvalidNamedBlocksFallback
    /\ FallbackInitializerNotRepeated
    /\ InitOnlyDynamicCoordinator
    /\ NoDynamicNoCoordinator
    /\ PanicActionNeverCompletes
    /\ PanicAbortContract
    /\ Panic101AbortPrefix
    /\ CleanupAndFlushAlwaysZero
    /\ DepthWithinBound

(* Reachability covers.  Each NotCover* operator is used as an invariant by
 * the runner.  TLC must produce a counterexample where the corresponding
 * cover predicate is true. *)

CoverDiamondCompletes ==
    state.scenario = "diamond"
    /\ state.stage = "complete"
    /\ state.modulesDone = <<1, 2, 3, 4>>
    /\ state.actionsCompleted = <<2, 1, 3, 4, 5, 6>>
    /\ state.entryCalls = <<"main">>
    /\ state.exitCode = 0

CoverIndependentKeyOrder ==
    state.scenario = "independent"
    /\ state.stage = "complete"
    /\ state.modulesDone = <<2, 1, 3>>
    /\ state.actionsCompleted = <<3, 2, 1, 4>>
    /\ state.entryCalls = <<"main">>
    /\ state.exitCode = 0

CoverImportCycle ==
    state.scenario = "import_cycle"
    /\ state.stage = "import_rejected"
    /\ state.diagnostics = {"ZOM3011"}
    /\ state.internalIncidents = 0

CoverReexportCycle ==
    state.scenario = "reexport_cycle"
    /\ state.stage = "import_rejected"
    /\ state.diagnostics = {"ZOM3014"}
    /\ state.internalIncidents = 0

CoverInitSelfCycle ==
    state.scenario = "init_self_cycle"
    /\ state.stage = "init_rejected"
    /\ state.diagnostics = {"ZOM4185"}
    /\ state.loweringStarted = FALSE

CoverPanicMidDag ==
    state.scenario = "panic_mid_dag"
    /\ state.stage = "panic_abort"
    /\ state.exitCode = 101
    /\ state.modulesDone = <<1, 2>>
    /\ state.moduleCalls = <<1, 2, 3>>
    /\ state.actionsCompleted = <<2, 1, 3, 4>>
    /\ state.entryCalls = <<>>
    /\ state.fallbackLoads = <<>>
    /\ state.cleanupEvents = <<>>
    /\ state.atexitCalls = 0
    /\ state.stdioFlushes = 0

CoverConstOnlyNoDynamic ==
    state.scenario = "const_only"
    /\ state.stage = "object_only"
    /\ state.actionsCompleted = <<>>
    /\ state.coordinatorEmitted = FALSE
    /\ state.coordinatorCalls = 0

CoverInitOnlyCoordinator ==
    state.scenario = "init_only"
    /\ state.stage = "complete"
    /\ state.modulesDone = <<2, 1, 3>>
    /\ state.actionsCompleted = <<3, 2, 1, 4>>
    /\ state.coordinatorEmitted = TRUE
    /\ state.coordinatorCalls = 1
    /\ state.entryCalls = <<>>
    /\ state.fallbackLoads = <<>>
    /\ state.exitCode = 0

CoverFallbackLet ==
    state.scenario = "fallback_let"
    /\ state.stage = "complete"
    /\ state.modulesDone = <<2, 1>>
    /\ state.actionsCompleted = <<3, 2, 1>>
    /\ state.entrySelection = "let"
    /\ state.fallbackLoads = <<"fallback:load:let">>
    /\ state.entryCalls = <<>>
    /\ state.exitCode = 0

CoverFallbackMut ==
    state.scenario = "fallback_mut"
    /\ state.stage = "complete"
    /\ state.modulesDone = <<2, 1>>
    /\ state.actionsCompleted = <<3, 2, 1>>
    /\ state.entrySelection = "mut"
    /\ state.fallbackLoads = <<"fallback:load:mut">>
    /\ state.entryCalls = <<>>
    /\ state.exitCode = 0

CoverConstFallback ==
    state.scenario = "fallback_const"
    /\ state.stage = "complete"
    /\ state.modulesDone = <<2, 1>>
    /\ state.actionsCompleted = <<3, 2, 1>>
    /\ state.entrySelection = "const"
    /\ state.fallbackLoads = <<"fallback:materialize:const">>
    /\ state.entryCalls = <<>>
    /\ state.exitCode = 0

CoverBaselineFallback ==
    state.scenario = "baseline_fallback"
    /\ state.stage = "complete"
    /\ state.modulesDone = <<>>
    /\ state.moduleCalls = <<>>
    /\ state.actionsCompleted = <<>>
    /\ state.coordinatorEmitted = FALSE
    /\ state.coordinatorCalls = 0
    /\ state.entrySelection = "let"
    /\ state.fallbackLoads = <<"baseline:fallback:let">>
    /\ state.entryCalls = <<>>
    /\ state.exitCode = 0

CoverInvalidNamedBlocksFallback ==
    state.scenario = "invalid_named"
    /\ state.stage = "entry_blocked"
    /\ state.coordinatorEmitted = FALSE
    /\ state.coordinatorCalls = 0
    /\ state.entryCalls = <<>>
    /\ state.fallbackLoads = <<>>
    /\ state.initSymbols = {
        ModuleInitSymbol(1),
        ModuleInitSymbol(2)
    }

NotCoverDiamondCompletes == ~CoverDiamondCompletes
NotCoverIndependentKeyOrder == ~CoverIndependentKeyOrder
NotCoverImportCycle == ~CoverImportCycle
NotCoverReexportCycle == ~CoverReexportCycle
NotCoverInitSelfCycle == ~CoverInitSelfCycle
NotCoverPanicMidDag == ~CoverPanicMidDag
NotCoverConstOnlyNoDynamic == ~CoverConstOnlyNoDynamic
NotCoverInitOnlyCoordinator == ~CoverInitOnlyCoordinator
NotCoverFallbackLet == ~CoverFallbackLet
NotCoverFallbackMut == ~CoverFallbackMut
NotCoverConstFallback == ~CoverConstFallback
NotCoverBaselineFallback == ~CoverBaselineFallback
NotCoverInvalidNamedBlocksFallback == ~CoverInvalidNamedBlocksFallback

(* Liveness and termination.  Sequential progress uses weak fairness. *)

CycleTerminal ==
    state.stage = "import_rejected" \/ state.stage = "init_rejected"

ValidTerminal ==
    state.stage \in {
        "complete",
        "panic_abort",
        "entry_blocked",
        "object_only"
    }

ValidGraphTermination ==
    state.scenario \in {
        "diamond",
        "independent",
        "panic_mid_dag",
        "const_only",
        "init_only",
        "fallback_let",
        "fallback_mut",
        "fallback_const",
        "baseline_fallback",
        "invalid_named",
        "five_module_order"
    } ~> ValidTerminal

CycleTermination ==
    state.scenario \in {
        "import_cycle",
        "reexport_cycle",
        "init_self_cycle"
    } ~> CycleTerminal

Termination ==
    ValidGraphTermination /\ CycleTermination

====
