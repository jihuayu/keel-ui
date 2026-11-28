// npx --yes terser@5.51.4 std/wasm/loader/keel-ui-agent.src.mjs --module -c passes=3 -m -o std/wasm/loader/keel-ui-agent.mjs

const bridges = new WeakMap()
const failure = code => ({ok: false, code})

// The trusted host adapter works from authenticated, policy-filtered semantic
// state. snapshot(), query(request), and prepareAct(request) are DOM-neutral.
// Closed queries inspect the semantic state without disclosing panels in the DOM.
// prepareAct preflights the whole turn and returns either {failed_step}, or
// {steps: [{ref, policy_kind, confirmation_prompt, commit}]}.
// Each commit is synchronous, revalidates its bound live ref and policy, and
// returns {code?, committed?, value?}, with value already filtered by policy.
// An expect step only reads through commit. The allow callback is focus-neutral.
// Confirmation leases default to five minutes and abort temporary preparation.
export function createAgent(state, {
  snapshot, query, prepareAct, allow, approvalTimeoutMs = 300000,
} = {}) {
  if (![snapshot, query, prepareAct, state?.isHumanEditing].every(fn => typeof fn === "function"))
    throw new TypeError("keel: resumed root and semantic agent adapter required")
  let tail = Promise.resolve(), nextTurn = 0
  const guard = action => state.guardHumanFocus?.(action) ?? action()

  async function act(request, authorize, stopped, signal) {
    const turn = new AbortController()
    const lifetime = signal ? AbortSignal.any([signal, turn.signal]) : turn.signal
    let complete = false
    try {
      const turn_id = ++nextTurn
      const receipt = {turn_id, ok: true, steps: [], reveals: [], values: Object.create(null)}
      const fail = (index, code) => ({...receipt, ok: false, failed_step: {index, code}})
      if (!Array.isArray(request?.steps)) return fail(null, "invalid_structure")
      for (const [index, step] of request.steps.entries())
        if (typeof step?.ref !== "string" || typeof step.action !== "string" || !Array.isArray(step.args))
          return fail(index, "invalid_structure")
      const {failed_step, steps} = await guard(() => prepareAct(request, {signal: lifetime}))
      if (failed_step) return fail(failed_step.index, failed_step.code)
      for (const [index, step] of request.steps.entries()) {
        const plan = steps[index]
        const ref = plan.ref
        const expects = step.action === "expect"
        if (stopped()) return fail(index, "cancelled")
        if (plan.policy_kind === "Hidden") return fail(index, "target_not_found")
        if (plan.policy_kind === "Deny") return fail(index, "policy_denied")
        if (!expects && state.isHumanEditing()) return fail(index, "human_editing")
        if (plan.policy_kind === "Confirm" || plan.confirmation_prompt) {
          if (expects) return fail(index, "approval_denied")
          const approval = await authorize(
            "confirm", {turn_id, index, ref, step, prompt: plan.confirmation_prompt}, lifetime)
          if (approval !== true) return fail(index, approval)
        }
        if (stopped()) return fail(index, "cancelled")
        if (!expects && state.isHumanEditing()) return fail(index, "human_editing")
        const {code, committed = !expects && !code, value} =
          guard(() => plan.commit({kind: "Agent", turn_id}))
        if (!code || committed) receipt.steps.push({index, ref, action: step.action, committed})
        if (code) return fail(index, code)
        if (value !== undefined) receipt.values[ref] = value
      }
      complete = true
      return receipt
    } finally {
      if (!complete) turn.abort()
    }
  }

  function invoke(operation, input, gate = allow, signal, external = false) {
    const request = structuredClone(input)
    const stopped = () => state.disposed || signal?.aborted
    const authorize = async (reason, detail, leaseSignal = signal) => {
      if (stopped()) return "cancelled"
      const lease = new AbortController()
      const deadline = AbortSignal.timeout(approvalTimeoutMs)
      const lifetime = AbortSignal.any([deadline, lease.signal, leaseSignal].filter(Boolean))
      try {
        const answer = await Promise.race([
          Promise.resolve().then(() => gate?.({
            operation, reason, request: structuredClone(request), signal: lifetime,
            ...structuredClone(detail),
          })),
          new Promise((_, reject) => {
            const abort = () => reject(deadline.aborted ? "approval_expired" : "cancelled")
            if (lifetime.aborted) abort()
            else lifetime.addEventListener("abort", abort, {once: true})
          }),
        ])
        if (answer === true) return true
        lease.abort()
        return reason === "external" ? "policy_denied" : "approval_denied"
      } catch (code) {
        lease.abort()
        return deadline.aborted ? "approval_expired" :
          typeof code === "string" ? code : "approval_denied"
      }
    }
    const pending = tail.then(async () => {
      if (stopped()) return failure("cancelled")
      if (external) {
        const approval = await authorize("external")
        if (approval !== true) return failure(approval)
      }
      if (stopped()) return failure("cancelled")
      if (operation === "snapshot") return guard(snapshot)
      if (operation === "act") return act(request, authorize, stopped, signal)
      if (!request || typeof request !== "object" || Array.isArray(request) ||
          (request.closed !== undefined && typeof request.closed !== "boolean"))
        return failure("invalid_structure")
      if (request.closed) {
        const approval = await authorize("closed")
        if (approval !== true) return failure(approval)
      }
      return stopped() ? failure("cancelled") : guard(() => query(request))
    })
    tail = pending.catch(() => {})
    return pending
  }

  const agent = {
    snapshot: () => invoke("snapshot"),
    query: (request = {}) => invoke("query", request),
    act: request => invoke("act", request),
  }
  bridges.set(agent, {invoke, document: state.root.ownerDocument})
  return agent
}

const string = {type: "string"}
const array = items => ({type: "array", items})
const object = (properties, required = []) => ({type: "object", properties, required})
const schemas = {
  snapshot: object({}),
  query: object({text: string, kind: string, within: string, closed: {type: "boolean"}, from: {}}),
  act: object({steps: array(object({ref: string, action: string, args: array({})}, ["ref", "action", "args"]))}, ["steps"]),
}
const descriptions = {
  snapshot: "Read the current Keel view",
  query: "Search the Keel view by text, kind, or section",
  act: "Apply a sequence of semantic actions to the Keel view",
}

export async function registerWebMcpTools(agent, {allow, modelContext} = {}) {
  if (typeof allow !== "function") throw new TypeError("keel: WebMCP requires an explicit allow callback")
  const {invoke, document} = bridges.get(agent)
  const registry = modelContext ?? document.modelContext ?? globalThis.navigator?.modelContext
  if (!registry?.registerTool) return
  const controller = new AbortController()
  const unregister = () => controller.abort()
  try {
    for (const [operation, inputSchema] of Object.entries(schemas)) {
      await registry.registerTool({
        name: "keel_" + operation,
        description: descriptions[operation],
        inputSchema,
        annotations: {
          untrustedContentHint: true,
          readOnlyHint: operation !== "act",
          consequentialHint: operation === "act",
        },
        execute(request, {signal} = {}) {
          const lifetime = signal ? AbortSignal.any([signal, controller.signal]) : controller.signal
          return invoke(operation, request, allow, lifetime, true)
        },
      }, {signal: controller.signal})
    }
  } catch (error) {
    unregister()
    throw error
  }
  return unregister
}
