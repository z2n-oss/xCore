-- Link each generated data file as its own xmake target.
import("core.base.option")
import("core.project.depend")
import("utils.progress")

function main(target, opt)
    local output = target:targetfile()
    local tool = target:dep("mkimage"):targetfile()
    local files = {tool, "tools/package.lua", "xmake.lua"}
    local args = {target:name() == "image" and "volume" or target:name(), output}
    local function input(file, name)
        table.insert(files, file)
        table.insert(args, name and name .. "=" .. file or file)
    end
    if target:name() == "services" then
        input("boot/services.conf")
    elseif target:name() == "archive" then
        input(target:dep("services"):targetfile(), "services.bin")
        input("boot/welcome.txt", "welcome.txt")
        input("LICENSE", "LICENSE")
        input("NOTICE", "NOTICE")
        for _, name in ipairs(table.wrap(target:values("programs"))) do
            local dependency = target:dep(name)
            local file = dependency:targetfile()
            input(file, dependency:is_shared() and path.filename(file) or name)
        end
    else
        for _, name in ipairs({"uefi", "kernel", "archive"}) do
            input(target:dep(name):targetfile())
        end
        input("boot/xcore.cfg")
    end
    depend.on_changed(function ()
        progress.show(opt.progress, "packing %s", output)
        if not option.get("dry-run") then
            os.mkdir(path.directory(output))
            os.vrunv(tool, args)
        end
    end, {dependfile = target:dependfile(), lastmtime = os.mtime(output),
          changed = target:is_rebuilt(), files = files, values = args, dryrun = option.get("dry-run")})
end
