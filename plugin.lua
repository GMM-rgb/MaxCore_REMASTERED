-- plugin.lua
function OnSetText(uri, text)
    local diffs = {}

    -- Replace standalone `async` and `await` keywords with 5 spaces
    -- Keeps exact 1:1 line and column offsets for hover/diagnostics
    for startPos, word, endPos in text:gmatch("()%f[%w_](a[sw][ya][ni][ct])%f[^%w_]()") do
        if word == "async" or word == "await" then
            diffs[#diffs + 1] = {
                start  = startPos,
                finish = endPos - 1,
                text   = "     ",
            }
        end
    end

    return diffs
end
