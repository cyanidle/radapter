.pragma library

function isContainer(type) {
    return type === "Row" || type === "Column" || type === "Grid" || type === "Flow"
}
