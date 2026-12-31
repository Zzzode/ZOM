---- MODULE TraceReplay ----
EXTENDS ModuleInitializationCore, GeneratedTrace

VARIABLE traceIndex

TraceInit ==
    Init
    /\ state.scenario = TraceScenario
    /\ state.lastEvent = TraceEvents[1]
    /\ traceIndex = 1

TraceTerminalStage ==
    state.stage \in {
        "complete",
        "panic_abort",
        "import_rejected",
        "init_rejected",
        "entry_blocked",
        "object_only"
    }

TraceAdvance ==
    traceIndex < Len(TraceEvents)
    /\ Next
    /\ state.lastEvent' = TraceEvents[traceIndex + 1]
    /\ state' # state
    /\ traceIndex' = traceIndex + 1

TraceFinish ==
    traceIndex = Len(TraceEvents)
    /\ TraceTerminalStage
    /\ state' = state
    /\ traceIndex' = traceIndex

TraceStep ==
    TraceAdvance \/ TraceFinish

TraceSpec ==
    TraceInit /\ [][TraceStep]_<<state, traceIndex>>

TraceExpectedDiagnosticSet ==
    IF TraceExpectedDiagnostic = "" THEN {}
    ELSE {TraceExpectedDiagnostic}

TraceAccepted ==
    traceIndex <= Len(TraceEvents)
    /\ (
        traceIndex = Len(TraceEvents)
        => (
            state.stage = TraceExpectedStage
            /\ state.exitCode = TraceExpectedExitCode
            /\ state.diagnostics = TraceExpectedDiagnosticSet
        )
    )

====
