# RMDB 环境配置文档

## 推荐实验环境

RMDB的推荐实验环境如下：

- **操作系统**: Ubuntu 18.04 (x86_64)
- **CMake**: 3.16及以上版本
- **GCC**: 7.1及以上版本，要求支持C++17等新标准

可以在上述 Linux 环境中编译和运行项目。

如果本机不是Ubuntu系统，而是Windows 10或macOS等其他系统，建议安装虚拟机进行开发，以下提供虚拟机安装的参考步骤。

---

## 虚拟机软件 VMware/VirtualBox

### 什么是虚拟机

我们使用虚拟机软件安装Linux操作系统。虚拟机（Virtual Machine）指通过软件模拟的具有完整硬件系统功能的、运行在一个完全隔离环境中的完整计算机系统。

### VMware

VMware是目前流行的虚拟机运行软件，在Windows/macOS主机上均可以安装使用。它在Windows和macOS中有不同的名字，但使用方法基本一致，请根据你主机的操作系统选择对应版本。

- [下载 Windows 版 VMware Workstation 16 Pro](https://www.vmware.com/products/workstation-pro.html)
- [下载 macOS 版本 VMware Fusion 12 Pro](https://www.vmware.com/products/fusion.html)

**注意**: VMware是收费软件，你可以选择试用一段时间，在激活过程中需要小心防范欺诈链接。

### VirtualBox

如果你不希望使用收费软件，我们推荐 [Oracle VM VirtualBox](https://www.virtualbox.org/)，它是一款优秀的开源跨平台虚拟化软件。

---

## WSL 2.0 (Windows Subsystem for Linux)

Windows 10/11 用户也可以使用 WSL 2.0 作为 Linux 开发环境。

**重要提示**: WSL开发环境默认安装为1.0版本，1.0并不能提供完整的Linux内核功能，你必须升级为WSL 2.0。

你也可以阅读Microsoft提供的官方文档：[适用于 Linux 的 Windows 子系统文档 | Microsoft Learn](https://learn.microsoft.com/zh-cn/windows/wsl/)

### WSL 2.0 相关注意事项

1. **性能影响**: 开启WSL 2.0后，会开启hyper-v虚拟层，这样可能会导致你的PC性能略有下降（10%以内，包括磁盘IO和CPU/GPU处理速度）。

2. **虚拟化软件兼容性**: 较旧版本的 VMware、VirtualBox 可能存在兼容性问题，无法正常启动时需要升级。

3. **性能要求**: PC机性能较弱且对于日常使用性能有较高要求的同学不建议部署WSL 2.0。

---

## Ubuntu 操作系统

### 安装 Ubuntu

安装并激活好虚拟机软件后，需要在VMware上安装Linux操作系统。

Linux是开源的操作系统，拥有数百个发行版，其中Ubuntu是一个非常流行的桌面发行版。我们本次实验中就采用Ubuntu操作系统作为Rucbase的运行环境。

**重要提示**: 我们强烈建议你使用Ubuntu系统，虽然在内部测试中，项目在原生Debian、CentOS和MacOS上也可以通过编译，但是仍然可能遇到一些始料未及的问题。

[下载 Ubuntu 20.04.5 LTS](https://ubuntu.com/download/desktop)

### 安装步骤

1. 下载好Ubuntu后，在VMware中选择 **文件 → 新建虚拟机**
2. 选择"安装程序光盘映像文件"，即刚才下载的iso文件
3. 按提示完成安装

### 换源（提高下载速度）

安装好系统之后，建议进行换源，以提高下载速度。Ubuntu官方的服务器在国外，速度较慢且时常断连。为了提高软件安装/更新速度，Ubuntu提供了选择服务器的功能，可以帮助我们使用位于国内的快速稳定的镜像服务器。

**操作步骤**:
1. 进入系统设置
2. 打开"软件和更新"
3. 在服务器列表中选择较近的服务器

**推荐源**: 清华源或阿里源

### 安装依赖环境

我们还需要安装RMDB的依赖环境，如gcc、cmake等。具体请参阅 [功能实现与测试](功能实现与测试.md)。

### Linux 学习资源

关于Linux的学习，还可以参考以下资料：

- [Linux教程](https://www.runoob.com/linux/linux-tutorial.html)
- [学习Linux命令行](https://linuxcommand.org/)

---

## 代码编辑器 VS Code

### 什么是 VS Code

VS Code（全称：Visual Studio Code）是一款由微软开发且跨平台的免费源代码编辑器。该软件支持：

- 语法高亮
- 代码自动补全
- 代码重构
- 查看定义功能
- 内置命令行工具和 Git 版本控制系统

用户可以更改主题和键盘快捷方式实现个性化设置，也可以通过内置的扩展程序商店安装扩展以拓展软件功能。

### 安装 VS Code

[下载 VS Code](https://code.visualstudio.com/)

在主机上下载并安装VS Code后，可以进行少量的配置，如：
- 安装C++扩展包
- 安装SSH相关扩展

### 其他 IDE 选择

我们推荐你使用VS Code，你也可以使用其他IDE或代码编辑工具，如：
- CLion
- Vim
- Emacs

**注意**: 使用其他工具请确保自己对其有一定的熟练度，在遇到部分配置问题时技术人员可能无法提供充足的支持。

---

## 在 VS Code 中使用 SSH 连接到虚拟机

### 安装 Remote SSH 扩展

需要在VS Code中安装SSH的相关扩展。

[官方教程](https://code.visualstudio.com/docs/remote/ssh)

### 配置步骤

1. 在VS Code扩展商店中搜索并安装 **Remote SSH**
2. 安装成功后进入配置页
3. 在配置文件中填入虚拟机的用户名等相关信息
4. 连接虚拟机

**配置文件示例**:

```
Host ubuntu-vm
    HostName 192.168.xxx.xxx
    User your_username
    Port 22
```

---

## Git 使用

对于不熟悉Git使用的同学，推荐阅读以下教程：

[Git教程 - 廖雪峰的官方网站](https://www.liaoxuefeng.com/wiki/896043488029600)

### Git 基本操作

```bash
# 克隆仓库
git clone https://github.com/zhchris-hub/DataBase-rucbase.git
cd DataBase-rucbase

# 查看状态
git status

# 添加文件
git add <file>

# 提交更改
git commit -m "commit message"

# 推送到远程
git push origin main

# 拉取更新
git pull origin main
```

---

## 总结

完成以上环境配置后，你就可以开始RMDB项目的开发工作了。建议按照以下顺序进行：

1. ✅ 安装虚拟机软件（VMware/VirtualBox）或配置WSL 2.0
2. ✅ 安装Ubuntu 20.04操作系统
3. ✅ 配置Ubuntu软件源（换源）
4. ✅ 安装依赖环境（gcc、cmake等）
5. ✅ 安装VS Code并配置SSH连接
6. ✅ 学习Git基本操作
7. ✅ 开始RMDB项目开发

如遇到问题，请参考相关文档或寻求技术支持。
