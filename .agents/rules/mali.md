# Mali Development Rules

## Target Device
- **GPU**: Mali-G925-Immortalis MC12
- **OS**: Android 17 (SDK 37)
- **Driver**: System Driver
- **Subgroup size**: 16

## Missing Vulkan Features & Limitations
- `VK_EXT_map_memory_placed`
- `VK_KHR_external_memory_fd` export
- BCn texture compression
- `sparseBinding`

## Rules

### Rule 1
Tuyệt đối không sửa logic HLE của nnSdk hoặc CPU loader.

### Rule 2
Mọi thay đổi cho Mali phải bọc sau cờ môi trường `DM_VK_MALI_STAGING=1` để không làm hỏng luồng gốc.

### Rule 3
Luôn đọc kỹ file liên quan trước khi sửa, không tự bịa struct Vulkan hoặc macro nội bộ.

### Rule 4
Sau mỗi lần sửa code, luôn chạy lệnh build để kiểm tra lỗi biên dịch.
