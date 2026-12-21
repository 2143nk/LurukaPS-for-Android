// Auto-import the newest form zip dropped into /storage/emulated/0/最新表单.
// Runs before server.js is loaded so every table reader sees the new export.
import fs from 'node:fs'
import path from 'node:path'
import zlib from 'node:zlib'
import { createHash } from 'node:crypto'
import { tableDirectory } from './config.js'

const DEFAULT_FORM_DIR = '/storage/emulated/0/最新表单'
const EXPORT_REQUIRED = ['tables_index.json', 'Tables', 'Config']

function tablesDirectory() {
    return path.resolve(tableDirectory())
}
function formDirectory() {
    const configured = process.env.LURUKAPS_FORM_DIR || process.env.AZUR_FORM_DIR
    if (configured) return configured
    // The standalone Android server app historically drops form zips here.
    // Other platforms must opt in through LURUKAPS_FORM_DIR.
    return process.platform === 'android' ? DEFAULT_FORM_DIR : null
}

function readAt(fd, position, length) {
    const buffer = Buffer.alloc(length)
    let offset = 0
    while (offset < length) {
        const n = fs.readSync(fd, buffer, offset, length - offset, position + offset)
        if (n <= 0) throw Error('Unexpected end of zip file')
        offset += n
    }
    return buffer
}

function findEndOfCentralDirectory(fd, size) {
    const tailSize = Math.min(size, 65557)
    const tail = readAt(fd, size - tailSize, tailSize)
    for (let i = tail.length - 22; i >= 0; i--) {
        if (tail.readUInt32LE(i) === 0x06054b50) {
            return {
                entries: tail.readUInt16LE(i + 10),
                cdSize: tail.readUInt32LE(i + 12),
                cdOffset: tail.readUInt32LE(i + 16),
            }
        }
    }
    throw Error('Not a zip file (missing end of central directory)')
}

function zipEntries(file) {
    const fd = fs.openSync(file, 'r')
    try {
        const size = fs.fstatSync(fd).size
        if (size < 22) throw Error('Not a zip file')
        const eocd = findEndOfCentralDirectory(fd, size)
        if (eocd.cdOffset === 0xffffffff || eocd.cdSize === 0xffffffff || eocd.entries === 0xffff)
            throw Error('ZIP64 form archives are not supported')
        const cd = readAt(fd, eocd.cdOffset, eocd.cdSize)
        const entries = []
        let p = 0
        for (let index = 0; index < eocd.entries; index++) {
            if (p + 46 > cd.length || cd.readUInt32LE(p) !== 0x02014b50) throw Error('Invalid zip central directory')
            const flags = cd.readUInt16LE(p + 8)
            const method = cd.readUInt16LE(p + 10)
            const compressedSize = cd.readUInt32LE(p + 20)
            const uncompressedSize = cd.readUInt32LE(p + 24)
            const nameLength = cd.readUInt16LE(p + 28)
            const extraLength = cd.readUInt16LE(p + 30)
            const commentLength = cd.readUInt16LE(p + 32)
            const localOffset = cd.readUInt32LE(p + 42)
            if (p + 46 + nameLength + extraLength + commentLength > cd.length) throw Error('Truncated zip entry')
            const nameBytes = cd.subarray(p + 46, p + 46 + nameLength)
            const name = nameBytes.toString(flags & 0x800 ? 'utf8' : 'utf8')
            entries.push({ name, method, compressedSize, uncompressedSize, localOffset })
            p += 46 + nameLength + extraLength + commentLength
        }
        return { fd, entries }
    } catch (error) {
        fs.closeSync(fd)
        throw error
    }
}

function extractZip(zipFile, targetDir) {
    const { fd, entries } = zipEntries(zipFile)
    try {
        const root = path.resolve(targetDir)
        let files = 0
        for (const entry of entries) {
            const name = entry.name.replace(/\\/g, '/')
            if (!name || name.endsWith('/')) continue
            if (name.startsWith('/') || name.split('/').includes('..')) throw Error(`Unsafe zip entry: ${entry.name}`)
            const destination = path.resolve(root, name)
            if (destination !== root && !destination.startsWith(root + path.sep))
                throw Error(`Unsafe zip entry: ${entry.name}`)
            const header = readAt(fd, entry.localOffset, 30)
            if (header.readUInt32LE(0) !== 0x04034b50) throw Error(`Invalid local header: ${entry.name}`)
            const nameLength = header.readUInt16LE(26), extraLength = header.readUInt16LE(28)
            const dataOffset = entry.localOffset + 30 + nameLength + extraLength
            let data
            if (entry.compressedSize === 0) data = Buffer.alloc(0)
            else {
                const raw = readAt(fd, dataOffset, entry.compressedSize)
                if (entry.method === 0) data = raw
                else if (entry.method === 8) data = zlib.inflateRawSync(raw)
                else throw Error(`Unsupported zip compression method ${entry.method}: ${entry.name}`)
            }
            fs.mkdirSync(path.dirname(destination), { recursive: true })
            fs.writeFileSync(destination, data)
            files++
        }
        return files
    } finally {
        fs.closeSync(fd)
    }
}

function findExportRoot(dir, depth = 0) {
    if (depth > 5) return null
    const stat = fs.statSync(dir, { throwIfNoEntry: false })
    if (!stat || !stat.isDirectory()) return null
    if (
        EXPORT_REQUIRED.every((name) => {
            const s = fs.statSync(path.join(dir, name), { throwIfNoEntry: false })
            if (!s) return false
            return name === 'tables_index.json' ? s.isFile() : s.isDirectory()
        })
    )
        return dir
    for (const child of fs.readdirSync(dir, { withFileTypes: true })) {
        if (!child.isDirectory()) continue
        const found = findExportRoot(path.join(dir, child.name), depth + 1)
        if (found) return found
    }
    return null
}

function sha256File(file) {
    return new Promise((resolve, reject) => {
        const hash = createHash('sha256')
        const stream = fs.createReadStream(file)
        stream.on('data', (chunk) => hash.update(chunk))
        stream.on('error', reject)
        stream.on('end', () => resolve(hash.digest('hex')))
    })
}

function markerFile(dataDir) {
    return path.join(dataDir, 'form_import.json')
}

function readMarker(dataDir) {
    try {
        return JSON.parse(fs.readFileSync(markerFile(dataDir), 'utf8'))
    } catch {
        return undefined
    }
}

function replaceExport(exportDir, newRoot, dataDir) {
    const backup = path.join(dataDir, 'export.before_import')
    let movedOld = false
    try {
        fs.rmSync(backup, { recursive: true, force: true })
        if (fs.existsSync(exportDir)) {
            fs.renameSync(exportDir, backup)
            movedOld = true
        }
        try {
            fs.renameSync(newRoot, exportDir)
        } catch (error) {
            if (movedOld) {
                try {
                    fs.renameSync(backup, exportDir)
                } catch {}
            }
            throw error
        }
        if (movedOld) fs.rmSync(backup, { recursive: true, force: true })
    } catch (error) {
        if (movedOld && !fs.existsSync(exportDir) && fs.existsSync(backup))
            try {
                fs.renameSync(backup, exportDir)
            } catch {}
        throw error
    }
}

export async function prepareFormTables(logger = console) {
    const tables = tablesDirectory()
    const exportDir = path.dirname(tables)
    const dataDir = path.dirname(exportDir)
    const formDir = formDirectory()
    fs.mkdirSync(dataDir, { recursive: true })
    if (!formDir) return { imported: false, reason: 'form-dir-unset' }
    let entries
    try {
        entries = fs
            .readdirSync(formDir, { withFileTypes: true })
            .filter((entry) => entry.isFile() && /\.zip$/i.test(entry.name))
            .map((entry) => {
                const file = path.join(formDir, entry.name)
                const stat = fs.statSync(file)
                return { file, name: entry.name, size: stat.size, mtimeMs: stat.mtimeMs }
            })
            .sort((a, b) => b.mtimeMs - a.mtimeMs || b.name.localeCompare(a.name))
    } catch (error) {
        logger.log(`[form-import] form directory unavailable (${formDir}): ${error.message}`)
        return { imported: false, reason: 'form-dir-missing' }
    }
    if (!entries.length) {
        logger.log(`[form-import] no zip in ${formDir}; keep existing tables`)
        return { imported: false, reason: 'no-zip' }
    }
    const latest = entries[0]
    const previous = readMarker(dataDir)
    if (
        previous &&
        previous.file === latest.name &&
        previous.size === latest.size &&
        previous.mtimeMs === latest.mtimeMs &&
        fs.existsSync(path.join(exportDir, 'tables_index.json'))
    ) {
        logger.log(`[form-import] newest zip unchanged (${latest.name}); keep existing tables`)
        return { imported: false, reason: 'unchanged', file: latest.file }
    }
    const staging = path.join(dataDir, `import_tmp_${process.pid}`)
    try {
        fs.rmSync(staging, { recursive: true, force: true })
        fs.mkdirSync(staging, { recursive: true })
        const files = extractZip(latest.file, staging)
        const root = findExportRoot(staging)
        if (!root) throw Error('zip does not contain tables_index.json + Tables/ + Config/')
        replaceExport(exportDir, root, dataDir)
        const sha256 = await sha256File(latest.file)
        fs.writeFileSync(
            markerFile(dataDir),
            JSON.stringify(
                {
                    file: latest.name,
                    size: latest.size,
                    mtimeMs: latest.mtimeMs,
                    sha256,
                    files,
                    importedAt: Date.now(),
                },
                null,
                2,
            ) + '\n',
        )
        logger.log(`[form-import] imported ${latest.name} (${files} files, sha256=${sha256})`)
        return { imported: true, file: latest.file, files, sha256 }
    } catch (error) {
        logger.error(`[form-import] failed to import ${latest.name}: ${error.message}; keep existing tables`)
        return { imported: false, reason: 'invalid-zip', file: latest.file, error: error.message }
    } finally {
        fs.rmSync(staging, { recursive: true, force: true })
    }
}
