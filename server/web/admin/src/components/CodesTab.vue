<template>
  <section>
    <div class="toolbar">
      <span class="muted">AnyCloud 后台下载的解锁凭证，一码一机；共 {{ items.length }} 条</span>
      <span class="spacer"></span>
      <button class="btn primary" @click="openGenerate">生成授权码</button>
      <button class="btn" @click="reload">刷新</button>
    </div>
    <p v-if="error" class="error">{{ error }}</p>

    <div class="card">
      <table class="table">
        <thead>
          <tr>
            <th>授权码</th>
            <th>绑定设备</th>
            <th>生成时间</th>
            <th>绑定时间</th>
            <th></th>
          </tr>
        </thead>
        <tbody>
          <tr v-for="item in items" :key="item.code">
            <td><span class="mono strong">{{ item.code }}</span></td>
            <td class="muted">{{ item.deviceId || '未绑定' }}</td>
            <td class="muted">{{ formatTime(item.createdAt) }}</td>
            <td class="muted">{{ formatTime(item.boundAt) }}</td>
            <td class="actions-cell">
              <button v-if="item.deviceId" class="btn small" @click="unbind(item)">解绑</button>
            </td>
          </tr>
          <tr v-if="!items.length">
            <td colspan="5" class="empty">暂无授权码，点击右上角生成</td>
          </tr>
        </tbody>
      </table>
    </div>

    <div v-if="showGenerate" class="modal-mask" @click.self="showGenerate = false">
      <form class="modal card" @submit.prevent="generate">
        <h2>生成授权码</h2>
        <label>生成数量
          <input v-model.number="form.count" type="number" min="1" max="500" required />
        </label>
        <p v-if="generateError" class="error">{{ generateError }}</p>
        <div class="actions">
          <button type="button" class="btn ghost" @click="showGenerate = false">取消</button>
          <button class="btn primary" :disabled="generating">
            {{ generating ? '生成中…' : '生成' }}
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

const showGenerate = ref(false)
const generating = ref(false)
const generateError = ref('')
const form = ref({ count: 5 })

async function reload() {
  error.value = ''
  try {
    const data = await api.get('/api/v1/admin/codes')
    items.value = data.items || []
  } catch (err) {
    error.value = err.message || '加载失败'
  }
}

function openGenerate() {
  form.value = { count: 5 }
  generateError.value = ''
  showGenerate.value = true
}

async function generate() {
  generateError.value = ''
  const count = Number(form.value.count)
  if (!count || count < 1) {
    generateError.value = '数量至少为 1'
    return
  }
  generating.value = true
  try {
    await api.post('/api/v1/admin/codes', { count })
    showGenerate.value = false
    await reload()
  } catch (err) {
    generateError.value = err.message || '生成失败'
  } finally {
    generating.value = false
  }
}

async function unbind(item) {
  if (!window.confirm(`解绑授权码「${item.code}」？解绑后可被其它设备使用。`)) return
  try {
    await api.del(`/api/v1/admin/codes/${encodeURIComponent(item.code)}`)
    await reload()
  } catch (err) {
    error.value = err.message || '解绑失败'
  }
}

onMounted(reload)
</script>

<style scoped>
.strong { font-weight: 600; }
.actions-cell { white-space: nowrap; }
</style>