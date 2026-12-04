import { bootDefault, connectRecovery, flashImage, readImage, readSlotNames, renameSlot, SERIAL_JTAG } from "./recovery.mjs";

const connectButton = document.getElementById("connect");
const flashButton = document.getElementById("flash");
const fileInput = document.getElementById("firmware");
const fileInfo = document.getElementById("file-info");
const progress = document.getElementById("progress");
const percentage = document.getElementById("percentage");
const statusBox = document.getElementById("status");
const statusTitle = document.getElementById("status-title");
const statusDetail = document.getElementById("status-detail");
const slots = document.getElementById("slots");
const editors = ["A", "B"].map((slot) => {
    const key = slot.toLowerCase();
    const form = document.getElementById(`rename-${key}`);
    return { slot, key, form, input: form.querySelector("input"), button: form.querySelector("button") };
});
const supported = window.isSecureContext && !!navigator.serial && !!crypto.subtle;

const slotLabels = new Map([
    ["CONFIRMED", "已确认"], ["READY TO TRY", "待试启动"], ["INSTALLED", "已安装"],
    ["EMPTY", "空闲"], ["DAMAGED", "镜像损坏"], ["BOOT FAILED", "启动失败"],
    ["OTHER IMAGE", "其他固件"], ["READ ERROR", "读取失败"], ["MISSING", "未找到"],
]);

let connection;
let image;
let busy = false;
let updating = false;
let slotNames = {};

function setStatus(title, detail, tone = "") {
    statusTitle.textContent = title;
    statusDetail.textContent = detail;
    statusBox.dataset.tone = tone;
}

function updateControls() {
    connectButton.disabled = !supported || busy;
    connectButton.textContent = connection ? "断开连接" : "连接手表";
    fileInput.disabled = !supported || busy;
    flashButton.disabled = busy || !connection || !image;
    for (const { slot, input, button } of editors) {
        input.disabled = button.disabled = busy || !connection || !slotNames[slot];
    }
}

function updateProgress(written, total) {
    const value = Math.floor(written * 100 / total);
    progress.value = value;
    percentage.textContent = `${value}%`;
}

function showSlots(status) {
    for (const [index, { slot, key, input }] of editors.entries()) {
        const { state, version } = status.slots[slot];
        const label = slotNames[slot];
        document.getElementById(`slot-${key}`).textContent =
            [slotLabels.get(state) ?? state, version, label?.imageId].filter(Boolean).join(" · ");
        document.getElementById(`selected-${key}`).hidden = status.selected !== `ota_${index}`;
        document.getElementById(`name-editor-${key}`).hidden = !label;
        input.value = label?.name ?? "";
    }
    slots.hidden = false;
}

async function disconnect() {
    const previous = connection;
    connection = undefined;
    slotNames = {};
    slots.hidden = true;
    await previous?.close();
}

connectButton.addEventListener("click", async () => {
    busy = true;
    updateControls();
    try {
        if (connection) {
            await disconnect();
            setStatus("已断开连接", "可重新选择手表的 USB 串口。");
            return;
        }
        const port = await navigator.serial.requestPort({ filters: [SERIAL_JTAG] });
        updateProgress(0, 1);
        setStatus("正在连接", "正在读取手表的救援状态。");
        const session = await connectRecovery(port, () => {
            setStatus("正在进入救援模式", "手表将重启，网页会尝试重新连接串口。");
        });
        connection = session.connection;
        slotNames = await readSlotNames(connection);
        showSlots(session.status);
        setStatus("手表已连接", Object.keys(slotNames).length ? "可命名槽位镜像，或选择 ETOS 固件文件更新。" :
                  "选择 ETOS 固件文件后即可开始更新。", "success");
    } catch (error) {
        if (connection) await disconnect();
        if (error.name === "NotFoundError") {
            setStatus("等待连接", "请选择手表的 USB 串口。");
        } else {
            setStatus("连接失败", error.message, "error");
        }
    } finally {
        busy = false;
        updateControls();
    }
});

for (const { slot, form, input } of editors) {
    form.addEventListener("submit", async (event) => {
        event.preventDefault();
        if (busy || !connection || !slotNames[slot]) return;
        busy = true;
        updateControls();
        try {
            const name = await renameSlot(connection, slot, input.value);
            slotNames[slot].name = input.value = name;
            setStatus(`${slot} 槽名称已保存`, name || "恢复页将显示该镜像的标识。", "success");
        } catch (error) {
            setStatus("保存名称失败", error.message, "error");
        } finally {
            busy = false;
            updateControls();
        }
    });
}

fileInput.addEventListener("change", async () => {
    const file = fileInput.files[0];
    image = undefined;
    fileInfo.textContent = "";
    fileInfo.dataset.tone = "";
    updateControls();
    if (!file) {
        return;
    }
    try {
        const candidate = await readImage(file);
        if (fileInput.files[0] === file) {
            image = candidate;
            const size = file.size < 1048576 ? `${(file.size / 1024).toFixed(1)} KiB` : `${(file.size / 1048576).toFixed(2)} MiB`;
            fileInfo.textContent = [candidate.version, size].filter(Boolean).join(" · ");
        }
    } catch (error) {
        if (fileInput.files[0] === file) {
            fileInfo.dataset.tone = "error";
            fileInfo.textContent = error.message;
        }
    }
    updateControls();
});

flashButton.addEventListener("click", async () => {
    if (busy || !connection || !image) {
        return;
    }
    busy = true;
    updating = true;
    updateControls();
    updateProgress(0, 1);
    setStatus("正在准备更新", "正在计算固件校验值，请保持 USB 连接。");
    let verified = false;
    try {
        await flashImage(connection, image.bytes, (written, total) => {
            if (written === 0) {
                setStatus("正在传输", "手表正在写入备用槽，请保持 USB 连接。");
            }
            updateProgress(written, total);
            if (written === total) {
                setStatus("正在校验", "传输完成，等待手表验证固件。");
            }
        });
        verified = true;
        setStatus("正在重启", "固件已校验，正在请求手表试启动新系统。");
        await bootDefault(connection);
        setStatus("已请求试启动", "请在手表上确认新系统启动并进入表盘。", "success");
    } catch (error) {
        if (verified) {
            setStatus("固件已写入，重启待确认", `请查看手表。若仍显示救援页，可选择待试启动的槽并启动。${error.message}`, "error");
        } else {
            setStatus("更新未获确认", `请确认手表处于救援模式后重新连接。${error.message}`, "error");
        }
    } finally {
        await disconnect();
        busy = false;
        updating = false;
        updateControls();
    }
});

navigator.serial?.addEventListener("disconnect", async (event) => {
    if (!busy && event.target === connection?.port) {
        busy = true;
        updateControls();
        await disconnect();
        busy = false;
        setStatus("手表已断开", "请重新插入 USB 数据线并连接。");
        updateControls();
    }
});

window.addEventListener("beforeunload", (event) => {
    if (updating) {
        event.preventDefault();
        event.returnValue = true;
    }
});

if (supported) {
    setStatus("等待连接", "连接手表并选择要写入的固件。");
} else {
    setStatus("串口不可用", "请在桌面版 Chrome 或 Edge 上通过 localhost 或 HTTPS 打开。", "error");
}
updateControls();
