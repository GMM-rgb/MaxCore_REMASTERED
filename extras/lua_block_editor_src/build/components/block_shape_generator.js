export var BlockShape;
(function (BlockShape) {
    BlockShape["NORMAL"] = "normal";
    BlockShape["HAT"] = "hat";
    BlockShape["C_BLOCK"] = "c-block";
    BlockShape["REPORTER"] = "reporter";
})(BlockShape || (BlockShape = {}));
function append_connector_profile(commands, start, end, edge_y, depth, corner_radius, vertical_direction, traversal) {
    const sign = vertical_direction;
    const nr = corner_radius;
    const d = depth;
    if (traversal === "left-to-right") {
        commands.push(`L ${start - nr} ${edge_y}`);
        commands.push(`Q ${start} ${edge_y} ${start} ${edge_y + sign * nr}`);
        commands.push(`L ${start} ${edge_y + sign * (d - nr)}`);
        commands.push(`Q ${start} ${edge_y + sign * d} ${start + nr} ${edge_y + sign * d}`);
        commands.push(`L ${end - nr} ${edge_y + sign * d}`);
        commands.push(`Q ${end} ${edge_y + sign * d} ${end} ${edge_y + sign * (d - nr)}`);
        commands.push(`L ${end} ${edge_y + sign * nr}`);
        commands.push(`Q ${end} ${edge_y} ${end + nr} ${edge_y}`);
        return;
    }
    commands.push(`L ${end + nr} ${edge_y}`);
    commands.push(`Q ${end} ${edge_y} ${end} ${edge_y + sign * nr}`);
    commands.push(`L ${end} ${edge_y + sign * (d - nr)}`);
    commands.push(`Q ${end} ${edge_y + sign * d} ${end - nr} ${edge_y + sign * d}`);
    commands.push(`L ${start + nr} ${edge_y + sign * d}`);
    commands.push(`Q ${start} ${edge_y + sign * d} ${start} ${edge_y + sign * (d - nr)}`);
    commands.push(`L ${start} ${edge_y + sign * nr}`);
    commands.push(`Q ${start} ${edge_y} ${start - nr} ${edge_y}`);
}
export function resolve_shape_connector_profile(width, height, radius, notch, stroke_width) {
    const outerRadius = Math.max(1, Math.min(radius, height / 2, width / 2));
    const cornerRadius = Math.max(1, Math.min(outerRadius, notch.depth / 2, notch.width / 2));
    const minimumStart = Math.max(outerRadius * 2, outerRadius + cornerRadius, outerRadius + stroke_width);
    const start = Math.max(minimumStart, notch.offset ?? minimumStart);
    const end = Math.min(start + notch.width * 2, width - outerRadius - cornerRadius);
    return {
        width: notch.width,
        depth: notch.depth,
        radius: cornerRadius,
        start,
        end,
        enabled: end - start > cornerRadius * 2,
    };
}
export var BlockLayoutCalculator;
(function (BlockLayoutCalculator) {
    function calculate_c_block(input) {
        const { geometry, padding } = input;
        const radius = Math.max(1, geometry.radius);
        const notchRadius = Math.max(1, Math.min(radius, geometry.notch.depth / 2, geometry.notch.width / 2));
        const minimumNotchStart = Math.max(radius * 2, radius + notchRadius, radius + input.stroke_width, geometry.notch.offset ?? 0);
        const bodyLeft = Math.max(radius * 2, input.body_indent ?? (radius * 2 + padding.x));
        const contentLeft = bodyLeft;
        const count = Math.max(1, input.body_content_heights.length, input.branch_label_heights.length, input.top_notch_offsets.length, input.bottom_notch_offsets.length);
        const bodySlots = [];
        const branchLabels = [];
        let cursorY = input.header.height + Math.max(2, input.spacing);
        for (let index = 0; index < count; index++) {
            if (index > 0) {
                const labelHeight = Math.max(0, input.branch_label_heights[index] ?? 0);
                const labelWidth = Math.max(0, input.branch_label_widths[index] ?? 0);
                if (labelHeight > 0) {
                    const textTop = cursorY + input.spacing;
                    branchLabels.push({ index, text_top: textTop, width: labelWidth });
                    cursorY = textTop + labelHeight + input.spacing;
                }
                else {
                    cursorY += Math.max(input.spacing, 2);
                }
            }
            const top = cursorY;
            const contentHeight = input.body_content_heights[index] ?? 0;
            const height = contentHeight > 0
                ? Math.max(input.minimum_connected_body_height ?? 24, contentHeight)
                : Math.max(24, input.minimum_body_height);
            const bottom = top + height;
            bodySlots.push({
                index,
                top,
                bottom,
                top_notch_offset: input.top_notch_offsets[index] === undefined
                    ? contentLeft + minimumNotchStart
                    : contentLeft + input.top_notch_offsets[index],
                bottom_notch_offset: input.bottom_notch_offsets[index] === undefined
                    ? contentLeft + minimumNotchStart
                    : contentLeft + input.bottom_notch_offsets[index],
                top_profile: input.top_profiles?.[index],
                bottom_profile: input.bottom_profiles?.[index],
            });
            cursorY = bottom;
        }
        const contentWidth = Math.max(input.body_content_width, ...input.branch_label_widths, 0);
        const bodyContentWidth = contentLeft + contentWidth + padding.x;
        const notchStart = Math.max(bodyLeft + minimumNotchStart, ...bodySlots.flatMap(slot => [slot.top_notch_offset ?? 0, slot.bottom_notch_offset ?? 0]));
        const requiredBodyNotchWidth = Math.max(...bodySlots.map(slot => Math.max((slot.top_notch_offset ?? bodyLeft + minimumNotchStart) + (slot.top_profile?.width ?? geometry.notch.width) * 2 + (slot.top_profile?.radius ?? notchRadius), (slot.bottom_notch_offset ?? bodyLeft + minimumNotchStart) + (slot.bottom_profile?.width ?? geometry.notch.width) * 2 + (slot.bottom_profile?.radius ?? notchRadius))), 0);
        const minimumNotchWidth = Math.max(notchStart + geometry.notch.width * 2 + radius + notchRadius + padding.x, requiredBodyNotchWidth + padding.x);
        const minimumOuterWidth = geometry.notch.width * 2 + radius * 3;
        const width = Math.max(input.header.width, bodyContentWidth, minimumNotchWidth, minimumOuterWidth);
        const bottomLip = radius * 2 + Math.max(0, input.body_rail_puffiness ?? 4);
        return {
            size: { width, height: cursorY + bottomLip },
            body_left: bodyLeft,
            content_left: contentLeft,
            body_slots: bodySlots,
            branch_labels: branchLabels,
        };
    }
    BlockLayoutCalculator.calculate_c_block = calculate_c_block;
})(BlockLayoutCalculator || (BlockLayoutCalculator = {}));
export var BlockShapeGenerator;
(function (BlockShapeGenerator) {
    BlockShapeGenerator.resolve_connector_profile = resolve_shape_connector_profile;
    function default_geometry(shape) {
        switch (shape) {
            case BlockShape.HAT:
                return { radius: 6, notch: { width: 14, depth: 8 }, top_notch: false, bottom_connector: true };
            case BlockShape.C_BLOCK:
                return { radius: 5, notch: { width: 14, depth: 8 }, top_notch: true, bottom_connector: true };
            case BlockShape.REPORTER:
                return { radius: 10, notch: { width: 14, depth: 8 }, top_notch: false, bottom_connector: false };
            default:
                return { radius: 5, notch: { width: 14, depth: 8 }, top_notch: true, bottom_connector: true };
        }
    }
    BlockShapeGenerator.default_geometry = default_geometry;
    function generate_path(options, notches = []) {
        const { width, height, radius, notch, stroke_width } = options;
        const profile = resolve_shape_connector_profile(width, height, radius, notch, stroke_width);
        const r = Math.max(1, Math.min(radius, height / 2, width / 2));
        const nr = profile.radius;
        const start = profile.start;
        const end = profile.end;
        const hasNotch = profile.enabled;
        const d = notch.depth;
        const cmds = [];
        const add = (command) => cmds.push(command);
        if (options.shape === BlockShape.HAT) {
            add(`M 0 ${r}`);
            add(`Q 0 0 ${r} 0`);
            add(`L ${width - r} 0`);
            add(`Q ${width} 0 ${width} ${r}`);
            add(`L ${width} ${height - r}`);
            add(`Q ${width} ${height} ${width - r} ${height}`);
            if (options.bottom_connector && hasNotch) {
                notches.push({ side: "bottom", position: { x: (start + end) / 2, y: height } });
                append_connector_profile(cmds, start, end, height, d, nr, 1, "left-to-right");
            }
            add(`L ${r} ${height}`);
            add(`Q 0 ${height} 0 ${height - r}`);
            add(`Z`);
            return cmds.join("\n");
        }
        if (options.shape === BlockShape.C_BLOCK) {
            const bodyLeft = Math.max(r * 2, Math.min(options.body_indent ?? 28, width - r * 2));
            const fallbackHeight = Math.max(24, options.body_height ?? 48);
            const fallbackTop = Math.max(r * 2, Math.min(options.body_top ?? (height - fallbackHeight - r * 2), height - r * 2));
            const slots = options.body_slots?.length
                ? options.body_slots
                : [{
                        index: 0,
                        top: fallbackTop,
                        bottom: Math.min(height - r, fallbackTop + fallbackHeight),
                        top_notch_offset: options.body_notch_offset,
                        bottom_notch_offset: options.body_notch_offset,
                    }];
            const topEnabled = options.top_notch && hasNotch;
            const bottomEnabled = options.bottom_connector && hasNotch;
            add(`M 0 ${r}`);
            add(`Q 0 0 ${r} 0`);
            if (topEnabled) {
                notches.push({ side: "top", position: { x: (start + end) / 2, y: 0 } });
                append_connector_profile(cmds, start, end, 0, d, nr, 1, "left-to-right");
            }
            add(`L ${width - r} 0`);
            add(`Q ${width} 0 ${width} ${r}`);
            for (const slot of slots) {
                const bodyTop = Math.max(r * 2, Math.min(slot.top, height - r * 2));
                const bodyBottom = Math.max(bodyTop + 1, Math.min(height - r, slot.bottom));
                const topProfile = slot.top_profile ?? { width: notch.width, depth: notch.depth, radius: nr };
                const bottomProfile = slot.bottom_profile ?? { width: notch.width, depth: notch.depth, radius: nr };
                const topMinimumStart = Math.max(r * 2, r + topProfile.radius, r + stroke_width);
                const bottomMinimumStart = Math.max(r * 2, r + bottomProfile.radius, r + stroke_width);
                const topStart = Math.max(bodyLeft + topMinimumStart, slot.top_notch_offset ?? options.body_notch_offset ?? bodyLeft + topMinimumStart);
                const topEnd = Math.min(topStart + topProfile.width * 2, width - r - topProfile.radius);
                const bottomStart = Math.max(bodyLeft + bottomMinimumStart, slot.bottom_notch_offset ?? options.body_notch_offset ?? bodyLeft + bottomMinimumStart);
                const bottomEnd = Math.min(bottomStart + bottomProfile.width * 2, width - r - bottomProfile.radius);
                add(`L ${width} ${bodyTop}`);
                if (topEnd - topStart > topProfile.radius * 2) {
                    append_connector_profile(cmds, topStart, topEnd, bodyTop, topProfile.depth, topProfile.radius, 1, "right-to-left");
                }
                add(`L ${bodyLeft} ${bodyTop}`);
                add(`L ${bodyLeft} ${bodyBottom}`);
                if (bottomEnd - bottomStart > bottomProfile.radius * 2) {
                    append_connector_profile(cmds, bottomStart, bottomEnd, bodyBottom, bottomProfile.depth, bottomProfile.radius, 1, "left-to-right");
                }
                add(`L ${width} ${bodyBottom}`);
            }
            add(`L ${width} ${height - r}`);
            add(`Q ${width} ${height} ${width - r} ${height}`);
            if (bottomEnabled) {
                notches.push({ side: "bottom", position: { x: (start + end) / 2, y: height } });
                append_connector_profile(cmds, start, end, height, d, nr, 1, "right-to-left");
            }
            add(`L ${r} ${height}`);
            add(`Q 0 ${height} 0 ${height - r}`);
            add(`L 0 ${r}`);
            add(`Z`);
            return cmds.join("\n");
        }
        add(`M 0 ${r}`);
        add(`L 0 ${height - r}`);
        add(`Q 0 ${height} ${r} ${height}`);
        if (options.bottom_connector && hasNotch) {
            notches.push({ side: "bottom", position: { x: (start + end) / 2, y: height } });
            append_connector_profile(cmds, start, end, height, d, nr, 1, "left-to-right");
        }
        add(`L ${width - r} ${height}`);
        add(`Q ${width} ${height} ${width} ${height - r}`);
        add(`L ${width} ${r}`);
        add(`Q ${width} 0 ${width - r} 0`);
        if (options.top_notch && hasNotch) {
            notches.push({ side: "top", position: { x: (start + end) / 2, y: 0 } });
            append_connector_profile(cmds, start, end, 0, d, nr, 1, "right-to-left");
        }
        add(`L ${r} 0`);
        add(`Q 0 0 0 ${r}`);
        add(`Z`);
        return cmds.join("\n");
    }
    BlockShapeGenerator.generate_path = generate_path;
})(BlockShapeGenerator || (BlockShapeGenerator = {}));
