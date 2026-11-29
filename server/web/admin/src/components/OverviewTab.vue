<template>
  <section>
    <p v-if="error" class="error">{{ error }}</p>
    <template v-if="stats">
      <div class="cards">
        <div class="card stat">
          <span class="stat-value">{{ stats.miniapps }}</span>
          <span class="stat-label">小程序总数</span>
        </div>
        <div class="card stat">
          <span class="stat-value">{{ stats.published }}</span>
          <span class="stat-label">已发布</span>
        </div>
        <div class="card stat">
          <span class="stat-value">{{ stats.releases }}</span>
          <span class="stat-label">容器版本</span>
        </div>
        <div class="card stat">
          <span class="stat-value">{{ stats.downloads }}</span>
          <span class="stat-label">累计下载</span>
        </div>
        <div class="card stat">
          <span class="stat-value">{{ stats.opens }}</span>
          <span class="stat-label">启动次数(PV)</span>
        </div>
        <div class="card stat">
          <span class="stat-value">{{ stats.uv }}</span>
          <span class="stat-label">独立设备(UV)</span>
        </div>
        <div class="card stat">
          <span class="stat-value">{{ formatBytes(stats.storage_bytes) }}</span>
          <span class="stat-label">存储占用</span>
        </div>
      </div>
      <div class="card section" v-if="analytics">
        <div class="card-header">
          <h2>AnyCloud 使用统计</h2>
          <p class="muted">启动 PV / 独立设备 UV，最近 {{ analytics.days.length }} 天</p>
        </div>
        <div class="cards">
          <div class="card stat">
            <span class="stat-value">{{ analytics.totals.opens }}</span>
            <span class="stat-label">累计启动 (PV)</span>
          </div>
          <div class="card stat">
            <span class="stat-value">{{ analytics.totals.uv }}</span>
            <span class="stat-label">累计独立设备 (UV)</span>
          </div>
          <div class="card stat">
            <span class="stat-value">{{ today.opens }}</span>
            <span class="stat-label">今日启动</span>
          </div>
          <div class="card stat">
            <span class="stat-value">{{ today.uv }}</span>
            <span class="stat-label">今日独立设备</span>
          </div>
        </div>
        <table class="table">
          <thead>
            <tr>
              <th>日期</th>
              <th>启动 (PV)</th>
              <th>页面浏览</th>
              <th>独立设备 (UV)</th>
            </tr>
          </thead>
          <tbody>
            <tr v-for="day in recentDays" :key="day.date">
              <td class="mono">{{ day.date }}</td>
              <td>{{ day.opens }}</td>
              <td>{{ day.views }}</td>
              <td>{{ day.uv }}</td>
            </tr>
          </tbody>
        </table>
      </div>

      <div class="card">
        <div class="card-header"><h2>最近更新</h2></div>
        <table class="table">
          <thead>
            <tr>
              <th>小程序</th>
              <th>ID</th>
              <th>分类</th>
              <th>版本</th>
              <th>下载</th>
              <th>启动</th>
              <th>UV</th>
              <th>更新时间</th>
            </tr>
          </thead>
          <tbody>
            <tr v-for="app in stats.recent" :key="app.id">
              <td>
                <div class="appcell">
                  <img v-if="app.icon_url" :src="app.icon_url" class="icon" alt="" />
                  <div v-else class="icon placeholder">{{ (app.title || '?').slice(0, 1) }}</div>
                  <span>{{ app.title }}</span>
                </div>
              </td>
              <td class="mono">{{ app.id }}</td>
              <td>{{ app.category }}</td>
              <td>{{ app.version }}</td>
              <td>{{ app.downloads }}</td>
              <td>{{ app.opens }}</td>
              <td>{{ app.uv }}</td>
              <td class="muted">{{ formatTime(app.updated_at) }}</td>
            </tr>
            <tr v-if="!stats.recent.length">
              <td colspan="8" class="empty">暂无小程序</td>
            </tr>
          </tbody>
        </table>
      </div>
    </template>
  </section>
</template>

<script setup>
import { computed, onMounted, ref } from 'vue'
import { api, formatBytes, formatTime } from '../api'

const stats = ref(null)
const analytics = ref(null)
const error = ref('')

const today = computed(() => {
  const days = analytics.value && analytics.value.days
  if (!days || !days.length) return { opens: 0, views: 0, uv: 0 }
  return days[days.length - 1]
})
const recentDays = computed(() => {
  const days = analytics.value && analytics.value.days
  return days ? [...days].reverse() : []
})

onMounted(async () => {
  try {
    stats.value = await api.get('/api/v1/admin/stats')
  } catch (err) {
    error.value = err.message || '加载失败'
  }
  try {
    analytics.value = await api.get('/api/v1/admin/analytics?app=cloud&days=14')
  } catch (err) {
    // 统计失败不影响概览其余内容
  }
})
</script>
