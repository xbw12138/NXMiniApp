<template>
  <section>
    <div class="toolbar">
      <span class="muted">客户端启动时拉取最新一条公告；同一设备只会看到同一条公告一次</span>
      <span class="spacer"></span>
      <button class="btn primary" @click="openCreate">新建公告</button>
      <button class="btn" @click="reload">刷新</button>
    </div>
    <p v-if="error" class="error">{{ error }}</p>

    <div class="card">
      <table class="table">
        <thead>
          <tr>
            <th>应用</th>
            <th>标题</th>
            <th>正文</th>
            <th>发布</th>
            <th>更新时间</th>
            <th></th>
          </tr>
        </thead>
        <tbody>
          <tr v-for="item in items" :key="item.id">
            <td><span class="app-badge">{{ appLabel(item.app) }}</span></td>
            <td>{{ item.title }}</td>
            <td class="muted ellipsis">{{ item.body }}</td>
            <td>
              <label class="switch">
                <input
                  type="checkbox"
                  :checked="item.published"
                  @change="togglePublished(item, $event.target.checked)"
                />
                <span></span>
              </label>
            </td>
            <td class="muted">{{ formatTime(item.updated_at) }}</td>
            <td>
              <button class="btn small" @click="openEdit(item)">编辑</button>
              <button class="btn small danger" @click="remove(item)">删除</button>
            </td>
          </tr>
          <tr v-if="!items.length">
            <td colspan="6" class="empty">暂无公告，先新建一条</td>
          </tr>
        </tbody>
      </table>
    </div>

    <div v-if="editor" class="modal-mask" @click.self="editor = null">
      <form class="modal card" @submit.prevent="save">
        <h2>{{ editor.id ? '编辑公告' : '新建公告' }}</h2>
        <label>应用
          <select v-model="editor.app">
            <option value="cloud">AnyCloud</option>
            <option value="miniapp">小程序容器</option>
          </select>
        </label>
        <label>标题<input v-model="editor.title" required maxlength="120" /></label>
        <label>正文（纯文本，支持换行）
          <textarea v-model="editor.body" rows="8"></textarea>
        </label>
        <label class="check">
          <input type="checkbox" v-model="editor.published" /> 立即发布
        </label>
        <p v-if="editorError" class="error">{{ editorError }}</p>
        <div class="actions">
          <button type="button" class="btn ghost" @click="editor = null">取消</button>
          <button type="submit" class="btn primary" :disabled="saving">
            {{ saving ? '保存中…' : '保存' }}
          </button>
        </div>
      </form>
    </div>
  </section>
</template>

<script setup>
import { onMounted, ref } from 'vue'
import { api, formatTime } from '../api'

const items = ref([])
const error = ref('')
const editor = ref(null)
const editorError = ref('')
const saving = ref(false)

const APP_LABELS = { cloud: 'AnyCloud', miniapp: '小程序容器' }
function appLabel(app) {
  return APP_LABELS[app] || app || '未标注'
}

async function reload() {
  error.value = ''
  try {
    const data = await api.get('/api/v1/admin/announcements')
    items.value = data.items || []
  } catch (err) {
    error.value = err.message || '加载失败'
  }
}

function openCreate() {
  editorError.value = ''
  editor.value = { id: 0, app: 'cloud', title: '', body: '', published: true }
}

function openEdit(item) {
  editorError.value = ''
  editor.value = { ...item }
}

async function save() {
  if (!editor.value) return
  const title = (editor.value.title || '').trim()
  if (!title) {
    editorError.value = '标题不能为空'
    return
  }
  saving.value = true
  editorError.value = ''
  try {
    const payload = {
      app: editor.value.app || 'cloud',
      title,
      body: editor.value.body || '',
      published: !!editor.value.published
    }
    if (editor.value.id) {
      await api.put(`/api/v1/admin/announcements/${editor.value.id}`, payload)
    } else {
      await api.post('/api/v1/admin/announcements', payload)
    }
    editor.value = null
    await reload()
  } catch (err) {
    editorError.value = err.message || '保存失败'
  } finally {
    saving.value = false
  }
}

async function togglePublished(item, value) {
  try {
    await api.patch(`/api/v1/admin/announcements/${item.id}/flags`, { published: value })
    await reload()
  } catch (err) {
    error.value = err.message || '更新失败'
  }
}

async function remove(item) {
  if (!window.confirm(`删除公告「${item.title}」？`)) return
  try {
    await api.del(`/api/v1/admin/announcements/${item.id}`)
    await reload()
  } catch (err) {
    error.value = err.message || '删除失败'
  }
}

onMounted(reload)
</script>

<style scoped>
.app-badge {
  display: inline-block;
  padding: 2px 8px;
  border-radius: 999px;
  background: rgba(13, 220, 120, 0.12);
  color: var(--accent);
  font-size: 12px;
}
</style>
