import { BlockBuilderMachine } from "./block_constructor.js";
export var VirtualMachine;
(function (VirtualMachine) {
    class Machine {
        block_registry = new Map();
        constructor(_options) { }
        inject_block(proto) {
            const existing = this.block_registry.get(proto.id);
            if (existing) {
                if (existing.proto !== proto)
                    throw new Error(`Block '${proto.id}' is already registered.`);
                return existing;
            }
            const definition = { id: proto.id, type: proto.type, proto };
            this.block_registry.set(proto.id, definition);
            return definition;
        }
        get_block(id) { return this.block_registry.get(id); }
        remove_block(id) { this.block_registry.delete(id); }
        get_blocks() { return [...this.block_registry.values()]; }
    }
    VirtualMachine.Machine = Machine;
})(VirtualMachine || (VirtualMachine = {}));
export var VirtualMachineParser;
(function (VirtualMachineParser) {
    class LuaCompileError extends Error {
        block_id;
        input_id;
        constructor(message, block_id, input_id) {
            super(message);
            this.block_id = block_id;
            this.input_id = input_id;
            this.name = "LuaCompileError";
        }
    }
    VirtualMachineParser.LuaCompileError = LuaCompileError;
    function is_reporter(block) {
        return block.type === BlockBuilderMachine.CommandBlocks.REP ||
            block.type === BlockBuilderMachine.OutputBlocks.STRING ||
            block.type === BlockBuilderMachine.OutputBlocks.BOOL;
    }
    function quote_lua_string(value) {
        const escaped = value.replace(/\\/g, "\\\\").replace(/"/g, '\\"')
            .replace(/\r/g, "\\r").replace(/\n/g, "\\n").replace(/\t/g, "\\t")
            .replace(/[\u0000-\u001F\u007F]/g, c => `\\${c.charCodeAt(0).toString().padStart(3, "0")}`);
        return `"${escaped}"`;
    }
    function compile_literal(input, block, input_id) {
        switch (input.type) {
            case BlockBuilderMachine.InputTypes.STRING: return quote_lua_string(String(input.content));
            case BlockBuilderMachine.InputTypes.NUMBER:
                if (typeof input.content !== "number" || !Number.isFinite(input.content))
                    throw new LuaCompileError(`Invalid number in input ${input_id}.`, block.id, input_id);
                return Object.is(input.content, -0) ? "0" : String(input.content);
            case BlockBuilderMachine.InputTypes.BOOL:
                if (typeof input.content !== "boolean")
                    throw new LuaCompileError(`Invalid boolean in input ${input_id}.`, block.id, input_id);
                return input.content ? "true" : "false";
            case BlockBuilderMachine.InputTypes.VARIABLE: {
                const variable = String(input.content).trim();
                if (!/^[A-Za-z_][A-Za-z0-9_]*$/.test(variable))
                    throw new LuaCompileError(`Invalid Lua variable name '${variable}'.`, block.id, input_id);
                return variable;
            }
            case BlockBuilderMachine.InputTypes.BLOCK:
                throw new LuaCompileError(`Block '${block.label}' has an empty BLOCK input (${input_id}).`, block.id, input_id);
            default: throw new LuaCompileError(`Unknown input type in block '${block.label}'.`, block.id, input_id);
        }
    }
    function compile_input(block, input_id, ancestry) {
        const index = block.inputs.findIndex((input, i) => (input.input_id ?? i) === input_id);
        if (index < 0)
            throw new LuaCompileError(`Template references nonexistent input {${input_id}} in '${block.label}'.`, block.id, input_id);
        const input = block.inputs[index];
        const connected = block.get_connected_input(index);
        if (connected) {
            if (!is_reporter(connected))
                throw new LuaCompileError(`Input ${input_id} contains a non-reporter block.`, block.id, input_id);
            return compile_expression(connected, ancestry);
        }
        return compile_literal(input, block, input_id);
    }
    function compile_template(block, ancestry) {
        if (ancestry.has(block))
            throw new LuaCompileError(`Circular reporter/body dependency detected in '${block.label}'.`, block.id);
        ancestry.add(block);
        try {
            const template = block.lua_op.trim();
            if (!template) {
                if (is_reporter(block))
                    throw new LuaCompileError(`Reporter '${block.label}' has no Lua template.`, block.id);
                return "";
            }
            let result = template.replace(/\{(\d+)\}/g, (_m, raw) => {
                const id = Number(raw);
                if (!Number.isSafeInteger(id))
                    throw new LuaCompileError(`Invalid template parameter: {${raw}}.`, block.id);
                return compile_input(block, id, ancestry);
            });
            result = result.replace(/\{body-(\d+)\}/g, (_match, rawIndex) => {
                const bodyIndex = Number(rawIndex);
                if (!Number.isSafeInteger(bodyIndex) || bodyIndex < 0) {
                    throw new LuaCompileError(`Invalid body placeholder {body-${rawIndex}}.`, block.id);
                }
                const body = block.get_body_stack(bodyIndex);
                return body ? compile_stack(body, ancestry) : "";
            });
            return result;
        }
        finally {
            ancestry.delete(block);
        }
    }
    function compile_expression(block, ancestry = new Set()) {
        if (!is_reporter(block))
            throw new LuaCompileError(`Block '${block.label}' is not an expression block.`, block.id);
        return compile_template(block, ancestry);
    }
    VirtualMachineParser.compile_expression = compile_expression;
    function compile_stack(start, ancestry = new Set()) {
        let root = start;
        const parentVisited = new Set();
        while (root.get_parent_block()) {
            if (parentVisited.has(root))
                throw new LuaCompileError("Circular parent connection detected while finding stack root.", root.id);
            parentVisited.add(root);
            root = root.get_parent_block();
        }
        const visited = new Set();
        const statements = [];
        let current = root;
        while (current) {
            if (visited.has(current))
                throw new LuaCompileError("Circular command-stack connection detected.", current.id);
            visited.add(current);
            if (is_reporter(current))
                throw new LuaCompileError(`Reporter '${current.label}' cannot be compiled as a command.`, current.id);
            const generated = compile_template(current, ancestry);
            if (generated.trim())
                statements.push(generated);
            current = current.get_next_block();
        }
        const output = statements.join("\n");
        console.debug("[Lua Builder] Compiled stack", {
            root: root.id, blocks: [...visited].map(block => ({ id: block.id, label: block.label })), lua: output,
        });
        return output;
    }
    VirtualMachineParser.compile_stack = compile_stack;
    function collect_body_members(blocks) {
        const members = new Set();
        const visit = (block) => {
            let stack = block;
            const seen = new Set();
            while (stack && !seen.has(stack)) {
                seen.add(stack);
                for (const bodyIndex of stack.get_body_indices()) {
                    const body = stack.get_body_stack(bodyIndex);
                    if (body && !members.has(body)) {
                        members.add(body);
                        visit(body);
                    }
                }
                stack = stack.get_next_block();
            }
        };
        for (const block of blocks)
            visit(block);
        return members;
    }
    function compile_workspace(blocks = BlockBuilderMachine.CreatedBlocks) {
        const bodyMembers = collect_body_members(blocks);
        const roots = blocks.filter(block => !block.is_template && !is_reporter(block) &&
            block.get_parent_block() === null && !bodyMembers.has(block));
        console.debug("[Lua Builder] Workspace compile roots", roots.map(root => ({ id: root.id, label: root.label })));
        const output = roots.map(root => compile_stack(root)).filter(lua => lua.trim()).join("\n\n");
        console.debug("[Lua Builder] Generated workspace Lua\n" + output);
        return output;
    }
    VirtualMachineParser.compile_workspace = compile_workspace;
    function parse_generation(target) {
        const block = target.proto;
        const generated = is_reporter(block) ? compile_expression(block) : compile_stack(block);
        console.debug("[Lua Builder] Generated block Lua", { id: block.id, label: block.label, lua: generated });
        return generated;
    }
    VirtualMachineParser.parse_generation = parse_generation;
})(VirtualMachineParser || (VirtualMachineParser = {}));
