export const taskSettingsKey = (id) => `lidar.task.${id}`;

export function readTaskSettings(id) {
    try {
        const value = JSON.parse(localStorage.getItem(taskSettingsKey(id)));
        if (Array.isArray(value?.binding?.cards) && Array.isArray(value?.settings?.azimuths)) return value;
    } catch {
        // Storage can be blocked by the browser.
    }
    return null;
}

export function saveTaskSettings(id, values) {
    try {
        localStorage.setItem(taskSettingsKey(id), JSON.stringify(values));
    } catch {
        // The task page can still submit its form directly.
    }
}
