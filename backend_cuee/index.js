import * as dotenv from 'dotenv';
import http from 'http';
import express from 'express';
import { MongoClient, UUID } from 'mongodb';
import { Aedes } from 'aedes';
import net from 'net';

dotenv.config();

const app = express();
const port = 8888;
const mqttPort = 1883;

const uri = `mongodb+srv://admin:${process.env.MONGODB_DB_PASSWORD}@cluster0.1bf4f.mongodb.net/?appName=Cluster0`;

const authenticatedClients = new Map();

const mongoClient = new MongoClient(uri);
await mongoClient.connect();
const database = mongoClient.db('Equilibrium');
const usersCollection = database.collection('Users');
const measurementsCollection = database.collection('Measurement');
const iotCollection = database.collection('IoT');

const MeasurementFrequency = {
  DAILY: 'daily',
  WEEKLY: 'weekly',
  MONTHLY: 'monthly',
  YEARLY: 'yearly'
};


class MeasurementData {
  constructor(voltage, current, frequency, activePower, powerFactor, activeEnergy) {
    this.voltage = voltage;
    this.current = current;
    this.frequency = frequency;
    this.activePower = activePower;
    this.powerFactor = powerFactor;
    this.activeEnergy = activeEnergy;
  }

  static fromPayload(payload) {
    try {
      const data = JSON.parse(payload);
      return new MeasurementData(
        data.voltage,
        data.current,
        data.frequency,
        data.activePower,
        data.powerFactor,
        data.activeEnergy
      );
    } catch (error) {
      console.error('Error parsing measurement data:', error);
      return null;
    }
  }
}

async function startServer() {
  const aedes = await Aedes.createBroker();

  // Require an auth key for MQTT connections
  aedes.authenticate = async (client, username, password, callback) => {
    const clientId = client.id;
    if (password) {
      const iotDevice = await iotCollection.findOne({ iotId: username, iotAuth: new UUID(password.toString()) });
      if (iotDevice) {
        const deviceId = username;
        authenticatedClients.set(clientId, deviceId);
        callback(null, true); // Authorized
      } else {
        const error = new Error('Authentication failed');
        error.returnCode = 4;
        callback(error, null); // Denied
      }
    } else {
      const error = new Error('Authentication failed');
      error.returnCode = 4; // Bad username or password
      callback(error, null); // Denied
    }
  };

  // Listen to 'send-measurement' topic
  aedes.on('publish', async (packet, client) => {
    if (packet.topic === 'send-measurement' && authenticatedClients.has(client ? client.id : '')) {
      const payload = packet.payload.toString();
      const deviceId = authenticatedClients.get(client.id);
      const timestamp = new Date();
      const measurementData = MeasurementData.fromPayload(payload);
      const measurementRecord = {
        iotId: deviceId,
        timestamp: timestamp,
        ...measurementData
      };
      await measurementsCollection.insertOne(measurementRecord);
      console.log(`[send-measurement] Received measurement from ${client.id} (Device ID: ${deviceId}): ${payload}`);
    } else if (packet.topic === 'change-user' && authenticatedClients.has(client ? client.id : '')) {
      const payload = packet.payload.toString();
      const deviceId = authenticatedClients.get(client.id);
      /*
      await usersCollection.updateMany(
        { iotDevices: deviceId },
        { $pull: { iotDevices: deviceId } }
      );
      */
      console.log(`[change-user] Device ID ${deviceId} has been unlinked from any user and client ${client.id} has been logged out.`);
      try {
        const data = JSON.parse(payload);
        const newUserId = data.userId;
        if (!newUserId) {
          console.warn(`[change-user] Payload missing userId. Device ID ${deviceId} remains unlinked.`);
          return;
        }
        const user = await usersCollection.findOne({ userId: newUserId });
        if (user) {
          await usersCollection.updateOne(
            { userId: newUserId },
            { $addToSet: { iotDevices: deviceId } }
          );
          console.log(`[change-user] Device ID ${deviceId} has been linked to user with auth ${newUserId}.`);
        } else {
          console.warn(`[change-user] No user found with auth ${newUserId}. Device ID ${deviceId} remains unlinked.`);
        }
      } catch (error) {
        console.error('Error processing change-user payload:', error);
      }
    }
  });

  aedes.on('client', async (client) => {
    console.log(`Client connected: ${client.id}`);
    if (authenticatedClients.has(client.id)) {
      const iotDevice = await iotCollection.findOne({ iotId: authenticatedClients.get(client.id) });
      if (iotDevice) {
        console.log(`Publishing initial state for device ${iotDevice.iotId} to client ${client.id}`);
        setTimeout(() => {
          const stateTopic = `outlet-state/${iotDevice.iotId}/0`;
          const statePayload = Buffer.from(String(iotDevice.outlets[0].state));
          aedes.publish({ topic: stateTopic, payload: statePayload }, (err) => {
            if (err) console.error('Publish error:', err);
          });
        }, 1500); // Delay to ensure client is ready to receive messages
      }
    }
  });

  aedes.on('clientDisconnect', (client) => {
    console.log(`Client disconnected: ${client.id}`);
    authenticatedClients.delete(client.id);
  });

  app.use(express.json()); 
  app.use(express.urlencoded({ extended: true })); 

  // 1. Serve your web page
  app.get('/', (req, res) => {
    res.send(`
      <h1>MQTT Server Running</h1>
      <p>The broker is now running on raw TCP at <strong>mqtt://localhost:${mqttPort}</strong>.</p>
      <p><em>Note: Web browsers cannot establish raw TCP connections. Please use a desktop client like MQTTX, MQTT Explorer, or a Node.js script to connect and test.</em></p>
    `);
  });

  app.post('/api/login', async (req, res) => {
    const { email, password } = req.body;
    try {
      const user = await usersCollection.findOne({ email: email, password: password });
      if (user) {
        res.json({ success: true, message: 'Login successful', userAuth: user.userAuth, iotAuth: user.iotAuth });
      } else {
        res.json({ success: false, message: 'Invalid credentials' });
      }
    } catch (error) {
      console.error('Error connecting to MongoDB:', error);
      res.status(500).json({ success: false, message: 'Internal server error' });
    }
  });

  app.get('/api/user-info', async (req, res) => {
    const authHeader = req.headers['authorization'];
    try {
      const user = await usersCollection.findOne({ userAuth: new UUID(authHeader) });
      if (user) {
        res.json({ success: true, userInfo: { userId: user.userId, username: user.username, email: user.email, iotDevices: user.iotDevices || [] } });
      } else {
        res.status(401).json({ success: false, message: 'Unauthorized' });
      }
    } catch (error) {
      console.error('Error fetching user info:', error);
      res.status(500).json({ success: false, message: 'Internal server error' });
    }
  });

  app.get('/api/iot-info', async (req, res) => {
    const authHeader = req.headers['authorization'];
    const iotId = req.query.iotId;
    try {
      const user = await usersCollection.findOne({ userAuth: new UUID(authHeader) });
      if (!user) {
        return res.status(401).json({ success: false, message: 'Unauthorized' });
      }
      if (!user.iotDevices || !user.iotDevices.includes(iotId)) {
        return res.status(403).json({ success: false, message: 'Forbidden: You do not have access to this IoT device' });
      }
      const iotDevice = await iotCollection.findOne({ iotId: iotId });
      if (iotDevice) {
        const { _id, iotAuth, ...iotInfo } = iotDevice;
        res.json({ success: true, iotInfo: iotInfo });
      } else {
        res.status(404).json({ success: false, message: 'IoT device not found' });
      }
    } catch (error) {
      console.error('Error fetching IoT info:', error);
      res.status(500).json({ success: false, message: 'Internal server error' });
    }
  });
  
  app.get('/api/iot-state', async (req, res) => {
    const authHeader = req.headers['authorization'];
    const iotId = req.query.iotId;
    try {
      const user = await usersCollection.findOne({ userAuth: new UUID(authHeader) });
      if (!user) {
        return res.status(401).json({ success: false, message: 'Unauthorized' });
      }
      if (!user.iotDevices || !user.iotDevices.includes(iotId)) {
        return res.status(403).json({ success: false, message: 'Forbidden: You do not have access to this IoT device' });
      }
      const iotDevice = await iotCollection.findOne({ iotId: iotId });
      if (iotDevice) {
        const outletState = iotDevice.outlets[0].state;
        res.json({ success: true, state: outletState });
      } else {
        res.status(404).json({ success: false, message: 'IoT device not found' });
      }
    } catch (error) {
      console.error('Error fetching IoT state:', error);
      res.status(500).json({ success: false, message: 'Internal server error' });
    }
  });

  app.post('/api/iot-state', async (req, res) => {
    const authHeader = req.headers['authorization'];
    try {
      const user = await usersCollection.findOne({ userAuth: new UUID(authHeader) });
      if (user) {
        const { iotId, newState } = req.body;
        if (!user.iotDevices || !user.iotDevices.includes(iotId)) {
          return res.status(403).json({ success: false, message: 'Forbidden: You do not have access to this IoT device' });
        }
        
        await iotCollection.updateOne(
          { iotId: iotId },
          { $set: { "outlets.0.state": newState } }
        );

        // Publish to MQTT. Ensure payload is a Buffer and handle the callback
        // to prevent Aedes from throwing an error if callback is missing.
        aedes.publish({ 
          topic: `outlet-state/${iotId}/0`, 
          payload: Buffer.from(String(newState)),
          qos: 0,
          retain: false
        }, (err) => {
          if (err) console.error('Publish error:', err);
        });

        res.json({ success: true, message: 'Outlet state updated successfully' });
      } else {
        res.status(401).json({ success: false, message: 'Unauthorized' });
      }
    } catch (error) {
      console.error('Error fetching user info:', error);
      res.status(500).json({ success: false, message: 'Internal server error' });
    }
  });

  app.get('/api/measurements', async (req, res) => {
    const measurementFrequency = req.query.frequency;
    const authHeader = req.headers['authorization'];
    try {
      const user = await usersCollection.findOne({ userAuth: new UUID(authHeader) });
      if (!user) {
        return res.status(401).json({ success: false, message: 'Unauthorized' });
      }
      let startDate;
      const now = new Date();
      switch (measurementFrequency.toLowerCase()) {
        case MeasurementFrequency.DAILY:
          startDate = new Date(now.getFullYear(), now.getMonth(), now.getDate());
          break;
        case MeasurementFrequency.WEEKLY:
          startDate = new Date(now.getFullYear(), now.getMonth(), now.getDate() - now.getDay());
          break;
        case MeasurementFrequency.MONTHLY:
          startDate = new Date(now.getFullYear(), now.getMonth(), 1);
          break;
        case MeasurementFrequency.YEARLY:
          startDate = new Date(now.getFullYear(), 0, 1);
          break;
        default:
          return res.status(400).json({ success: false, message: 'Invalid measurement frequency' });
      }
      const iotDevices = user.iotDevices || [];
      const measurementsPromises = iotDevices.map(async (deviceId) => {
        return await measurementsCollection.find({ iotId: deviceId, timestamp: { $gte: startDate } }).toArray();
      });
      const measurements = await Promise.all(measurementsPromises);
      res.json({ success: true, measurements: measurements.flat() });
    } catch (error) {
      console.error('Error fetching measurements:', error);
      res.status(500).json({ success: false, message: 'Internal server error' });
    }
  });

  // 2. Create the HTTP server using the Express app
  const server = http.createServer(app);

  // 3. Create raw TCP MQTT server
  const mqttServer = net.createServer(aedes.handle);
  mqttServer.listen(mqttPort, () => {
    console.log(`MQTT Broker available at mqtt://localhost:${mqttPort}`);
  });

  server.listen(port, () => {
    console.log(`HTTP Server running at http://localhost:${port}`);
  });
}

startServer();
