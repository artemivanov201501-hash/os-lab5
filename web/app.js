const $ = id => document.getElementById(id);

async function getJson(url) {
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), 5000);
  try {
    const response = await fetch(url, { signal: controller.signal });
    const data = await response.json();
    if (!response.ok)
      throw new Error(data.error || `HTTP ${response.status}`);
    return data;
  } finally {
    clearTimeout(timer);
  }
}

let historyBusy = false;
$("history").addEventListener("submit", async event => {
  event.preventDefault();
  if (historyBusy) return;
  $("rows").replaceChildren();
  $("status").textContent = "";
  const utc = id => Date.parse($(id).value + "Z") / 1000;
  const from = utc("from"), to = utc("to");
  const step = $("step").value;
  if (!Number.isSafeInteger(from) || !Number.isSafeInteger(to)
      || from < 0 || from >= to) {
    $("status").textContent = "Укажите корректный период UTC";
    return;
  }
  historyBusy = true;
  for (const id of ["from", "to", "step", "show"]) $(id).disabled = true;
  $("status").textContent = "Загрузка...";

  try {
    const q = new URLSearchParams({ from, to, step });
    const data = await getJson("/api/history?" + q);
    showHistory(data, from, to, step);
  } catch (error) {
    $("rows").replaceChildren();
    $("status").textContent = error.name === "AbortError"
      ? "Время ожидания истекло" : error.message;
  } finally {
    historyBusy = false;
    for (const id of ["from", "to", "step", "show"]) $(id).disabled = false;
  }
});

function showHistory(data, from, to, step) {
  const count = data?.summary?.count, mean = data?.summary?.mean;
  if (data?.from !== from || data?.to !== to || data?.step !== step
      || !Array.isArray(data.rows) || data.rows.length > 5000
      || !Number.isSafeInteger(count) || count < 0
      || (count === 0 ? mean !== null : !Number.isFinite(mean)))
    throw new Error("Некорректная статистика");
  let total = 0;
  for (const row of data.rows) {
    if (!Number.isSafeInteger(row.time) || row.time < from || row.time >= to
        || !Number.isFinite(new Date(row.time * 1000).getTime())
        || !Number.isFinite(row.temperature)
        || !Number.isSafeInteger(row.count) || row.count <= 0
        || (step === "raw" && row.count !== 1))
      throw new Error("Некорректная строка статистики");
    total += row.count;
  }
  if (!Number.isSafeInteger(total) || total !== count)
    throw new Error("Не совпадает число измерений");

  for (const row of data.rows) {
    const tr = document.createElement("tr");
    const values = [new Date(row.time * 1000).toISOString(),
                    row.temperature.toFixed(2), row.count];
    for (const value of values) {
      const td = document.createElement("td");
      td.textContent = String(value);
      tr.append(td);
    }
    $("rows").append(tr);
  }
  $("status").textContent = count === 0 ? "Нет данных за период"
    : "Среднее: " + mean.toFixed(2) + " °C";
}

async function pollCurrent() {
  try {
    const data = await getJson("/api/current");
    const t = data?.measured_at, value = data?.temperature;
    if (typeof data?.stale !== "boolean") throw new Error("Неверный ответ");
    if (value === null && t === null && data.stale) {
      $("current").textContent = "Измерений пока нет";
    } else {
      if (!Number.isFinite(value) || !Number.isSafeInteger(t) || t < 0
          || !Number.isFinite(new Date(t * 1000).getTime()))
        throw new Error("Неверный ответ");
      $("current").textContent = value.toFixed(2) + " °C; "
        + new Date(t * 1000).toISOString()
        + (data.stale ? "; данные устарели" : "");
    }
  } catch (error) {
    $("current").textContent = "Нет обновления: " + error.message;
  } finally {
    setTimeout(pollCurrent, 2000);
  }
}
pollCurrent();
